export type Role = "viewer" | "operator" | "admin";

export interface Session {
  username: string;
  role: Role;
  csrf_token?: string;
}

export type ServiceState =
  | "stopped" | "waiting" | "starting" | "healthy" | "unhealthy"
  | "backoff" | "stopping" | "failed" | "unknown";

export interface ServiceStatus {
  name: string;
  state: ServiceState;
  critical?: boolean;
  pid: number | null;
  restarts: number | null;
  since: string | null;
  last_exit_code: number | null;
  last_exit_signal: number | null;
  detail: string;
  cpu_percent: number | null;
  rss_bytes: number | null;
}

export interface SimulatedReading {
  name: string;
  value: number;
  unit: string;
}

export interface TelemetryPoint {
  at: string;
  cpu_percent: number | null;
  mem_used_bytes: number | null;
  mem_limit_bytes: number | null;
  disk_used_bytes: number | null;
  disk_total_bytes: number | null;
  rx_bps: number | null;
  tx_bps: number | null;
  rtt_ms: number | null;
}

export type DeviceStatus = "online" | "offline" | "never";
export type Health = "healthy" | "degraded" | "failed" | "unknown";

export interface Device {
  id: string;
  display_name: string;
  group: string | null;
  profile: string;
  virtual: boolean;
  status: DeviceStatus;
  health: Health;
  current_version: string;
  previous_version: string;
  installed_versions?: string[] | null;
  agent_version: string;
  os?: string;
  kernel?: string;
  arch?: string;
  enrolled_at?: string | null;
  revoked_at?: string | null;
  cert_not_after?: string | null;
  reserved_reason?: string;
  reserved_by?: string;
  reserved_at?: string | null;
  last_seen_at: string | null;
  rtt_ms: number | null;
  telemetry: (Partial<TelemetryPoint> & { load1?: number; process_count?: number }) | null;
  services: ServiceStatus[];
  simulated: SimulatedReading[];
}

export type Severity = "info" | "warning" | "critical";

export interface DeviceEvent {
  id: string;
  at: string;
  received_at?: string | null;
  device_id: string | null;
  source?: "device" | "server";
  kind: string;
  severity: Severity;
  service: string;
  experiment_id: string;
  message: string;
  attrs: Record<string, string>;
}

export type CommandState = "pending" | "sent" | "accepted" | "succeeded" | "failed" | "rejected" | "expired";

export interface Command {
  id: string;
  device_id: string;
  kind: string;
  params: Record<string, unknown> | null;
  state: CommandState;
  message: string;
  log_lines: string[] | null;
  created_by: string;
  created_at: string;
  sent_at: string | null;
  accepted_at: string | null;
  finished_at: string | null;
  expires_at?: string | null;
  attempts: number;
}

export interface Group {
  name: string;
  devices?: number;
}

export interface ManifestService {
  name: string;
  exec: string;
  args: string[] | null;
  depends_on: string[] | null;
  critical: boolean;
  health: { interval_ms: number; timeout_ms: number; failures: number; start_grace_ms: number };
  restart: { max_restarts: number; window_ms: number; backoff_initial_ms: number; backoff_max_ms: number };
  limits: { memory_mb: number; nofile: number };
}

export interface Manifest {
  schema: number;
  name: string;
  version: string;
  arch: string;
  profiles: string[];
  min_agent_version: string;
  artifact: { sha256: string; size: number };
  created_at: string;
  notes: string;
  services: ManifestService[];
}

export interface Release {
  version: string;
  status: "available" | "quarantined";
  manifest: Manifest;
  key_id: string;
  signature_valid: boolean | null;
  sha256: string;
  size: number;
  uploaded_by: string;
  uploaded_at: string;
  quarantine_reason: string;
}

export type DeploymentState =
  | "scheduled" | "running" | "paused" | "succeeded" | "failed"
  | "cancelled" | "rolling_back" | "rolled_back";

export type TargetState =
  | "pending" | "dispatched" | "verifying" | "downloading" | "installing" | "switching"
  | "health_check" | "succeeded" | "rejected" | "rolling_back" | "rolled_back" | "failed" | "skipped";

export interface DeploymentTarget {
  device_id: string;
  state: TargetState;
  wave: number;
  from_version: string;
  attempts: number;
  message: string;
  bytes_done?: number | null;
  bytes_total?: number | null;
  started_at: string | null;
  finished_at: string | null;
}

export interface DeploymentConfig {
  canary_count?: number;
  concurrency?: number;
  max_failures?: number;
  health_timeout_ms?: number;
  soak_ms?: number;
  max_retries?: number;
  offline_wait_ms?: number;
  force?: boolean;
}

export interface Deployment {
  id: string;
  version: string;
  strategy: "canary" | "rolling";
  state: DeploymentState;
  state_reason: string;
  config: DeploymentConfig;
  created_by: string;
  created_at: string;
  started_at: string | null;
  finished_at: string | null;
  scheduled_at?: string | null;
  experiment_id?: string | null;
  targets: DeploymentTarget[];
}

export type ExperimentKind =
  | "process_kill" | "process_hang" | "network_loss" | "network_delay" | "cpu_stress"
  | "memory_pressure" | "sensor_disconnect" | "corrupted_artifact" | "failed_startup" | "server_interruption";

export interface Experiment {
  id: string;
  kind: ExperimentKind;
  /** Null when the fault hits the server itself. */
  device_id: string | null;
  service: string;
  duration_ms: number;
  magnitude: number | null;
  state: "running" | "passed" | "failed" | "aborted";
  expected: string;
  started_at: string;
  injected_at: string | null;
  detected_at: string | null;
  cleared_at: string | null;
  recovered_at: string | null;
  detection_ms: number | null;
  recovery_ms: number | null;
  availability_pct: number | null;
  outcome: string;
  evidence: string[];
  created_by?: string;
  deployment_id?: string | null;
  finished_at?: string | null;
}

export interface AuditEntry {
  id?: string | number;
  at: string;
  actor: string;
  role: string;
  action: string;
  target: string;
  outcome: string;
  remote_ip: string;
  detail: unknown;
}

export interface Alert {
  id: string;
  rule: string;
  severity: Severity;
  device_id: string | null;
  service: string | null;
  deployment_id: string | null;
  message: string;
  since: string;
}

export interface Overview {
  /** Revoked devices are counted only in `revoked`. */
  devices: Record<"total" | "revoked" | DeviceStatus | Health, number>;
  versions: { version: string; count: number }[] | null;
  active_deployments: Deployment[] | null;
  running_experiments: Experiment[] | null;
  recent_incidents: DeviceEvent[] | null;
  alerts_firing: number;
  availability_24h_pct: number | null;
  /** Share of the period for which the server knows whether the devices were available. */
  availability_24h_measured_pct: number | null;
}

export interface FleetMetrics {
  range: string;
  availability_pct: number | null;
  availability_measured_pct: number | null;
  availability: { at: string; pct: number | null; measured_pct: number | null }[] | null;
  rtt: { at: string; p50_ms: number | null; p95_ms: number | null }[] | null;
  command_latency: {
    count: number;
    p50_ms: number | null;
    p95_ms: number | null;
    by_kind: { kind: string; count: number; p50_ms: number | null; p95_ms: number | null }[] | null;
  } | null;
  deployment_durations: { id: string; version: string; state: DeploymentState; duration_ms: number | null; finished_at: string }[] | null;
  recovery_timeline:
    | {
        experiment_id: string;
        kind: ExperimentKind;
        device_id: string | null;
        at: string;
        detection_ms: number | null;
        recovery_ms: number | null;
        state: Experiment["state"];
      }[]
    | null;
}

export interface Spread {
  count: number;
  p50_ms: number | null;
  p95_ms: number | null;
  max_ms: number | null;
}

export interface Rate {
  total: number;
  succeeded: number;
  success_rate: number | null;
}

export interface LabSummary {
  kinds:
    | {
        kind: ExperimentKind;
        runs: number;
        passed: number;
        failed: number;
        aborted: number;
        detection: Spread | null;
        recovery: Spread | null;
        mttr_ms: number | null;
        /** Runs in the mean, and runs that never recovered and so cannot be in it. */
        mttr_runs: number;
        unrecovered: number;
      }[]
    | null;
  mttr_ms: number | null;
  mttr_runs: number;
  unrecovered: number;
  deployments: Rate;
  rollbacks: Rate;
  commands: Rate;
}

export interface FieldChange {
  field: string;
  a: unknown;
  b: unknown;
}

export interface ReleaseDiff {
  a: string;
  b: string;
  same_artifact: boolean;
  size_delta: number;
  services: { added: string[] | null; removed: string[] | null; changed: { name: string; fields: FieldChange[] }[] | null };
  fields: FieldChange[] | null;
}

export interface VerifyResult {
  version: string;
  signature_valid: boolean;
  checksum_valid: boolean;
  manifest_valid: boolean;
  key_id: string;
  verified_at: string;
  message: string;
}
