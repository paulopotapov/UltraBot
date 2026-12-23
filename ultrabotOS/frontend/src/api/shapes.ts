import type { Command, Device, DeviceEvent, ServiceState, ServiceStatus } from "./types";

export interface Items<T> {
  items: T[] | null;
}

const STATES: ServiceState[] = ["stopped", "waiting", "starting", "healthy", "unhealthy", "backoff", "stopping", "failed"];

/** Accepts both "healthy" and the wire enum name "SERVICE_HEALTHY". */
export function serviceState(raw: string | undefined): ServiceState {
  const s = (raw ?? "").toLowerCase().replace(/^service_/, "") as ServiceState;
  return STATES.includes(s) ? s : "unknown";
}

export const servicesOf = (d: Device): ServiceStatus[] => (d.services ?? []).map((s) => ({ ...s, state: serviceState(s.state) }));

export const commandLines = (c: Command | undefined): string[] => c?.log_lines ?? [];

export const eventAttrs = (e: DeviceEvent): [string, string][] => Object.entries(e.attrs ?? {});

export function query(params: Record<string, string | number | undefined>): string {
  const q = new URLSearchParams();
  for (const [k, v] of Object.entries(params)) if (v !== undefined && v !== "") q.set(k, String(v));
  const s = q.toString();
  return s ? `?${s}` : "";
}
