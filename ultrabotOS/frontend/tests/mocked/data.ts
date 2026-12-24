import type { AuditEntry, Command, Deployment, Device, DeviceEvent, Experiment, FleetMetrics, LabSummary, Manifest, Overview, Release, TelemetryPoint } from "../../src/api/types";

/** Fixed so that screenshots and texts do not drift. */
export const NOW = Date.parse("2026-12-23T14:30:00Z");
export const ago = (seconds: number) => new Date(NOW - seconds * 1000).toISOString();

const MIB = 1024 * 1024;

const service = (name: string, over: Partial<Device["services"][number]> = {}): Device["services"][number] => ({
  name,
  state: "healthy",
  critical: name !== "motion-mock",
  pid: 40 + name.length,
  restarts: 0,
  since: ago(3600),
  last_exit_code: 0,
  last_exit_signal: 0,
  detail: "",
  cpu_percent: 1.4,
  rss_bytes: 9 * MIB,
  ...over,
});

export function device(n: number, over: Partial<Device> = {}): Device {
  const id = `ubot-00${n}`;
  return {
    id,
    display_name: ["", "Ward 3 corridor", "Operating theatre 2", "Isolation room 7", "Emergency entrance", "Lab floor"][n] ?? id,
    group: n < 3 ? "surgery" : null,
    profile: "ultrabot-virtual",
    virtual: true,
    status: "online",
    health: "healthy",
    current_version: "1.0.0",
    previous_version: "",
    agent_version: "0.1.0",
    os: "Ubuntu 24.04",
    arch: "x86_64",
    enrolled_at: "2026-12-22T16:00:00Z",
    cert_not_after: "2027-12-23T10:00:00Z",
    last_seen_at: ago(1),
    rtt_ms: 2.4 + n / 10,
    telemetry: { cpu_percent: 6.2 + n, mem_used_bytes: 74 * MIB, mem_limit_bytes: 512 * MIB, process_count: 9 },
    services: [service("sensor-sim"), service("nav-core"), service("motion-mock")],
    simulated: [
      { name: "battery_voltage", value: 25.314, unit: "V" },
      { name: "uv_lamp_temperature", value: 31.2, unit: "°C" },
    ],
    ...over,
  };
}

export const devices = (): Device[] => [
  device(1),
  device(2, { health: "degraded", services: [service("sensor-sim"), service("nav-core", { state: "backoff", restarts: 3, last_exit_signal: 9, detail: "restart in 2 s" }), service("motion-mock")] }),
  device(3, { status: "offline", health: "unknown", last_seen_at: ago(340) }),
  device(4, { current_version: "1.1.0", previous_version: "1.0.0", health: "failed", services: [service("sensor-sim"), service("nav-core", { state: "failed", restarts: 5, last_exit_code: 1 }), service("motion-mock", { state: "stopped", pid: 0 })] }),
  device(5, { virtual: false, profile: "ultrabot-mk1", simulated: [] }),
];

export const manifest = (version: string, over: Partial<Manifest> = {}): Manifest => ({
  schema: 1,
  name: "ultrabot-stack",
  version,
  arch: "x86_64",
  profiles: ["ultrabot-virtual"],
  min_agent_version: "0.1.0",
  artifact: { sha256: "ab".repeat(32), size: 1_834_221 },
  created_at: ago(90_000),
  notes: "",
  services: ["sensor-sim", "nav-core", "motion-mock"].map((name) => ({
    name,
    exec: `bin/${name}`,
    args: [],
    depends_on: name === "nav-core" ? ["sensor-sim"] : [],
    critical: name !== "motion-mock",
    health: { interval_ms: 500, timeout_ms: 1000, failures: 3, start_grace_ms: 5000 },
    restart: { max_restarts: 5, window_ms: 60_000, backoff_initial_ms: 250, backoff_max_ms: 8000 },
    limits: { memory_mb: 128, nofile: 256 },
  })),
  ...over,
});

export const release = (version: string, over: Partial<Release> = {}): Release => ({
  version,
  status: "available",
  manifest: manifest(version),
  key_id: "3f9a1c0b7de25a41",
  signature_valid: true,
  sha256: "ab".repeat(32),
  size: 1_834_221,
  uploaded_by: "admin",
  uploaded_at: ago(80_000),
  quarantine_reason: "",
  ...over,
});

export const releases = (): Release[] => [
  release("1.0.0"),
  release("1.1.0"),
  release("1.2.0", { status: "quarantined", quarantine_reason: "Rollout stopped: 1 failure, 0 allowed" }),
  release("1.9.0", { manifest: manifest("1.9.0", { notes: "lab:failed-startup" }) }),
];

export const event = (n: number, over: Partial<DeviceEvent> = {}): DeviceEvent => ({
  id: `ev-${n}`,
  at: ago(n * 30),
  device_id: "ubot-002",
  kind: "service.exited",
  severity: "warning",
  service: "nav-core",
  experiment_id: "",
  message: "",
  attrs: { exit_code: "", exit_signal: "9", pid: "48" },
  ...over,
});

export const events = (): DeviceEvent[] => [
  event(1, { id: "ev-r", kind: "service.recovered", severity: "info", experiment_id: "exp-1", attrs: { down_ms: "1240", detect_ms: "18" } }),
  event(2, { id: "ev-x", experiment_id: "exp-1" }),
  event(4, { kind: "service.failed", device_id: "ubot-004", severity: "critical", message: "Restart budget used up", attrs: {} }),
  event(9, { kind: "device.offline", device_id: "ubot-003", severity: "critical", service: "", attrs: {} }),
  event(20, { kind: "server.started", device_id: null, severity: "info", service: "", attrs: {} }),
];

export const command = (over: Partial<Command> = {}): Command => ({
  id: "cmd-1",
  device_id: "ubot-001",
  kind: "service",
  params: { op: "restart", service: "nav-core" },
  state: "pending",
  message: "",
  log_lines: null,
  created_by: "operator",
  created_at: ago(5),
  sent_at: null,
  accepted_at: null,
  finished_at: null,
  attempts: 0,
  ...over,
});

export const deployment = (over: Partial<Deployment> = {}): Deployment => ({
  id: "0f6c2b1e-dep-1",
  version: "1.1.0",
  strategy: "canary",
  state: "running",
  state_reason: "",
  config: { canary_count: 1, concurrency: 2, max_failures: 0, health_timeout_ms: 30_000, soak_ms: 5000, max_retries: 0, force: false },
  created_by: "operator",
  created_at: ago(60),
  started_at: ago(59),
  finished_at: null,
  targets: [
    { device_id: "ubot-004", state: "succeeded", wave: 0, from_version: "1.0.0", attempts: 1, message: "", started_at: ago(59), finished_at: ago(42) },
    { device_id: "ubot-001", state: "downloading", wave: 1, from_version: "1.0.0", attempts: 1, message: "", bytes_done: 917_504, bytes_total: 1_834_221, started_at: ago(20), finished_at: null },
    { device_id: "ubot-002", state: "health_check", wave: 1, from_version: "1.0.0", attempts: 1, message: "", started_at: ago(21), finished_at: null },
    { device_id: "ubot-003", state: "pending", wave: 2, from_version: "1.0.0", attempts: 0, message: "", started_at: null, finished_at: null },
  ],
  ...over,
});

export const deployments = (): Deployment[] => [
  deployment(),
  deployment({
    id: "7a11d0c4-dep-0",
    version: "1.2.0",
    state: "rolled_back",
    state_reason: "1 device failed, 0 allowed",
    created_at: ago(5000),
    started_at: ago(5000),
    finished_at: ago(4930),
    targets: [
      { device_id: "ubot-001", state: "rolled_back", wave: 0, from_version: "1.0.0", attempts: 1, message: "nav-core answered FAIL for 30 s", started_at: ago(5000), finished_at: ago(4930) },
      { device_id: "ubot-002", state: "skipped", wave: 1, from_version: "1.0.0", attempts: 0, message: "", started_at: null, finished_at: null },
    ],
  }),
];

export const experiment = (over: Partial<Experiment> = {}): Experiment => ({
  id: "exp-1",
  kind: "process_kill",
  device_id: "ubot-002",
  service: "nav-core",
  duration_ms: 0,
  magnitude: null,
  state: "passed",
  expected: "nav-core is restarted and healthy again",
  started_at: ago(61),
  injected_at: ago(60),
  detected_at: ago(59.98),
  cleared_at: ago(60),
  recovered_at: ago(58.74),
  detection_ms: 18,
  recovery_ms: 1240,
  availability_pct: 98.7,
  outcome: "nav-core was killed and became healthy again",
  evidence: ["ev-x", "ev-r"],
  created_by: "operator",
  finished_at: ago(55),
  ...over,
});

export const experiments = (): Experiment[] => [
  experiment(),
  experiment({ id: "exp-2", kind: "network_loss", device_id: "ubot-001", service: "", duration_ms: 15_000, started_at: ago(900), injected_at: ago(899), detected_at: ago(896), cleared_at: ago(884), recovered_at: ago(881.79), detection_ms: 3010, recovery_ms: 2210, availability_pct: 71.2, finished_at: ago(880), evidence: [] }),
  experiment({ id: "exp-3", kind: "sensor_disconnect", state: "failed", started_at: ago(2000), injected_at: ago(1999), detected_at: null, cleared_at: null, recovered_at: null, detection_ms: null, recovery_ms: null, availability_pct: null, outcome: "No event proved the fault", evidence: [], finished_at: ago(1900) }),
];

export const summary = (): LabSummary => ({
  kinds: [
    { kind: "process_kill", runs: 12, passed: 12, failed: 0, aborted: 0, detection: { count: 12, p50_ms: 18, p95_ms: 31, max_ms: 44 }, recovery: { count: 12, p50_ms: 1240, p95_ms: 1610, max_ms: 1702 }, mttr_ms: 1302, mttr_runs: 12, unrecovered: 0 },
    { kind: "sensor_disconnect", runs: 1, passed: 0, failed: 1, aborted: 0, detection: null, recovery: null, mttr_ms: null, mttr_runs: 0, unrecovered: 1 },
  ],
  mttr_ms: 1302,
  mttr_runs: 12,
  unrecovered: 1,
  deployments: { total: 9, succeeded: 7, success_rate: 7 / 9 },
  rollbacks: { total: 0, succeeded: 0, success_rate: null },
  commands: { total: 210, succeeded: 208, success_rate: 208 / 210 },
});

export const overview = (): Overview => ({
  devices: { total: 5, revoked: 0, online: 4, offline: 1, never: 0, healthy: 2, degraded: 1, failed: 1, unknown: 1 },
  versions: [
    { version: "1.0.0", count: 4 },
    { version: "1.1.0", count: 1 },
  ],
  active_deployments: [deployment()],
  running_experiments: [],
  recent_incidents: events().filter((e) => e.severity !== "info"),
  alerts_firing: 2,
  availability_24h_pct: 99.996,
  availability_24h_measured_pct: 100,
});

export const alerts = () => [
  { id: "a1", rule: "service_failed", severity: "critical", device_id: "ubot-004", service: "nav-core", deployment_id: null, message: "nav-core used up its restart budget", since: ago(120) },
  { id: "a2", rule: "device_offline", severity: "warning", device_id: "ubot-003", service: null, deployment_id: null, message: "Last seen 340 s ago", since: ago(337) },
];

/** 15 minutes at 5 s, with a two-minute silence and one missing round trip time. */
export function telemetry(): TelemetryPoint[] {
  const out: TelemetryPoint[] = [];
  for (let s = 900; s >= 0; s -= 5) {
    if (s < 420 && s > 300) continue;
    const wave = Math.sin(s / 40);
    out.push({
      at: ago(s),
      cpu_percent: 9 + wave * 3 + (s % 35 === 0 ? 8 : 0),
      mem_used_bytes: (74 + wave * 2) * MIB,
      mem_limit_bytes: 512 * MIB,
      disk_used_bytes: 41 * MIB,
      disk_total_bytes: 2048 * MIB,
      rx_bps: 900 + wave * 300,
      tx_bps: 2400 + wave * 500,
      rtt_ms: s === 200 ? null : 2.6 + wave * 0.5,
    });
  }
  return out;
}

export function metrics(): FleetMetrics {
  const steps = Array.from({ length: 61 }, (_, i) => 3600 - i * 60);
  return {
    range: "1h",
    availability_pct: 99.41,
    availability_measured_pct: 100,
    availability: steps.map((s) => ({ at: ago(s), pct: s < 1500 && s > 1100 ? 80 : 100, measured_pct: 100 })),
    rtt: steps.map((s) => ({ at: ago(s), p50_ms: 2.5 + Math.sin(s / 300) * 0.4, p95_ms: 6 + Math.cos(s / 200) * 1.5 })),
    command_latency: { count: 44, p50_ms: 212, p95_ms: 1480, by_kind: [{ kind: "service", count: 30, p50_ms: 190, p95_ms: 1480 }, { kind: "get_logs", count: 14, p50_ms: 38, p95_ms: 61 }] },
    deployment_durations: [{ id: "7a11d0c4-dep-0", version: "1.2.0", state: "rolled_back", duration_ms: 70_000, finished_at: ago(1930) }],
    recovery_timeline: [
      { experiment_id: "exp-2", kind: "network_loss", device_id: "ubot-001", at: ago(900), detection_ms: 3010, recovery_ms: 2210, state: "passed" },
      { experiment_id: "exp-1", kind: "process_kill", device_id: "ubot-002", at: ago(61), detection_ms: 18, recovery_ms: 1240, state: "passed" },
      { experiment_id: "exp-3", kind: "sensor_disconnect", device_id: "ubot-002", at: ago(2000), detection_ms: null, recovery_ms: null, state: "failed" },
    ],
  };
}

export const audit = (count: number, from = 0): AuditEntry[] =>
  Array.from({ length: count }, (_, i) => ({
    id: from + i,
    at: ago((from + i) * 20),
    actor: i % 3 ? "operator" : "admin",
    role: i % 3 ? "operator" : "admin",
    action: i % 4 ? "service.restart" : "auth.login",
    target: `ubot-00${(i % 5) + 1}/nav-core`,
    outcome: i % 7 === 6 ? "denied" : "success",
    remote_ip: "172.20.0.1",
    detail: {},
  }));
