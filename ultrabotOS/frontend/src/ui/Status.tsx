import type { ReactNode } from "react";
import { words } from "../lib/format";

export type Tone = "good" | "warn" | "bad" | "active" | "off" | "unknown";

/** Each tone has its own outline, so status reads without colour. */
const SHAPES: Record<Tone, ReactNode> = {
  good: (
    <>
      <circle cx="8" cy="8" r="7" fill="currentColor" />
      <path d="M4.8 8.2 7 10.4l4.2-4.6" className="status-cut" />
    </>
  ),
  warn: (
    <>
      <path d="M8 1.2 15.3 14.2H.7Z" fill="currentColor" stroke="currentColor" strokeLinejoin="round" />
      <path d="M8 6v3.6M8 11.9v.1" className="status-cut" />
    </>
  ),
  bad: (
    <>
      <path d="M5 1h6l4 4v6l-4 4H5l-4-4V5Z" fill="currentColor" />
      <path d="m5.6 5.6 4.8 4.8m0-4.8-4.8 4.8" className="status-cut" />
    </>
  ),
  active: (
    <>
      <circle cx="8" cy="8" r="6" fill="none" stroke="currentColor" strokeWidth="2" />
      <circle cx="8" cy="8" r="2.6" fill="currentColor" />
    </>
  ),
  off: (
    <>
      <circle cx="8" cy="8" r="6" fill="none" stroke="currentColor" strokeWidth="2" />
      <path d="M5 8h6" stroke="currentColor" strokeWidth="2" />
    </>
  ),
  unknown: <circle cx="8" cy="8" r="6" fill="none" stroke="currentColor" strokeWidth="2" strokeDasharray="2.6 2.1" />,
};

export function StatusIcon({ tone }: { tone: Tone }) {
  return (
    <svg className={`status-icon tone-${tone}`} viewBox="0 0 16 16" aria-hidden="true">
      {SHAPES[tone]}
    </svg>
  );
}

export function StatusMark({ tone, children, title }: { tone: Tone; children: ReactNode; title?: string }) {
  return (
    <span className="status" title={title}>
      <StatusIcon tone={tone} />
      <span>{children}</span>
    </span>
  );
}

const MAP: Record<string, [Tone, string]> = {
  online: ["good", "Online"],
  offline: ["bad", "Offline"],
  never: ["unknown", "Never connected"],
  healthy: ["good", "Healthy"],
  degraded: ["warn", "Degraded"],
  unhealthy: ["warn", "Unhealthy"],
  backoff: ["warn", "Waiting to restart"],
  waiting: ["active", "Waiting for a dependency"],
  starting: ["active", "Starting"],
  stopping: ["active", "Stopping"],
  stopped: ["off", "Stopped"],
  unknown: ["unknown", "Unknown"],
  // releases
  available: ["good", "Available"],
  quarantined: ["bad", "Quarantined"],
  // deployments and targets
  scheduled: ["off", "Scheduled"],
  running: ["active", "Running"],
  paused: ["warn", "Paused"],
  succeeded: ["good", "Succeeded"],
  failed: ["bad", "Failed"],
  cancelled: ["off", "Cancelled"],
  rolling_back: ["warn", "Rolling back"],
  rolled_back: ["warn", "Rolled back"],
  pending: ["off", "Waiting"],
  dispatched: ["active", "Sent to device"],
  verifying: ["active", "Verifying"],
  downloading: ["active", "Downloading"],
  installing: ["active", "Installing"],
  switching: ["active", "Switching version"],
  health_check: ["active", "Checking health"],
  rejected: ["bad", "Rejected"],
  skipped: ["off", "Skipped"],
  // experiments
  passed: ["good", "Passed"],
  aborted: ["off", "Aborted"],
  // commands
  sent: ["active", "Sent to device"],
  accepted: ["active", "Accepted by device"],
  expired: ["bad", "Expired"],
  // event severity
  info: ["off", "Info"],
  warning: ["warn", "Warning"],
  critical: ["bad", "Critical"],
};

export function toneOf(state: string): Tone {
  return MAP[state]?.[0] ?? "unknown";
}

export function labelOf(state: string | null | undefined): string {
  if (!state) return "Unknown";
  return MAP[state]?.[1] ?? words(state);
}

export function State({ value }: { value: string | null | undefined }) {
  const v = value || "unknown";
  return <StatusMark tone={toneOf(v)}>{labelOf(v)}</StatusMark>;
}
