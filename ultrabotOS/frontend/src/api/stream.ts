import { useSyncExternalStore } from "react";
import { me } from "./client";
import { invalidate, invalidateSoon, patch, patchAll } from "./store";
import type { Command, Deployment, Device, Experiment } from "./types";

export type StreamStatus = "connecting" | "live" | "lost";
export interface StreamState {
  status: StreamStatus;
  /** When the current status began. */
  since: number;
}

let state: StreamState = { status: "connecting", since: Date.now() };
const subs = new Set<() => void>();
let source: EventSource | null = null;
let retry = 0;
let retryTimer: number | undefined;
let everLive = false;

function set(status: StreamStatus) {
  if (state.status === status) return;
  state = { status, since: Date.now() };
  subs.forEach((s) => s());
}

interface List<T> {
  items: T[] | null;
}

function upsert<T extends object>(key: keyof T, next: T, addNew: boolean) {
  return (data: unknown) => {
    const list = data as List<T>;
    const items = list.items ?? [];
    const i = items.findIndex((x) => x[key] === next[key]);
    if (i < 0) return addNew ? { ...list, items: [next, ...items] } : list;
    return { ...list, items: items.map((x, n) => (n === i ? { ...x, ...next } : x)) };
  };
}

const merge = (next: object) => (data: unknown) => ({ ...(data as object), ...next });

const handlers: Record<string, (data: never) => void> = {
  device(d: Device) {
    patch("/devices", upsert<Device>("id", d, true));
    patch(`/devices/${d.id}`, merge(d));
    invalidateSoon("/overview", 3000);
  },
  event(e: { device_id?: string }) {
    invalidateSoon("/events", 1000);
    if (e.device_id) invalidateSoon(`/devices/${e.device_id}/events`, 1000);
    invalidateSoon("/overview", 3000);
  },
  command(c: Command) {
    patch(`/commands/${c.id}`, merge(c));
    patchAll((p) => p === "/commands" || p.startsWith("/commands?"), upsert<Command>("id", c, false));
    invalidateSoon("/commands", 2000);
  },
  deployment(d: Deployment) {
    patch("/deployments", upsert<Deployment>("id", d, true));
    patch(`/deployments/${d.id}`, merge(d));
    invalidateSoon("/overview", 3000);
    // A failed rollout quarantines its release.
    invalidateSoon("/releases", 3000);
  },
  experiment(x: Experiment) {
    patch("/experiments", upsert<Experiment>("id", x, true));
    patch(`/experiments/${x.id}`, merge(x));
    if (x.state !== "running") invalidateSoon("/experiments/summary", 1000);
  },
  alert() {
    invalidateSoon("/alerts", 500);
    invalidateSoon("/overview", 3000);
  },
};

function open() {
  const es = new EventSource("/api/v1/stream");
  source = es;
  es.onopen = () => {
    retry = 0;
    // Anything could have changed while the stream was down.
    if (everLive) invalidate();
    everLive = true;
    set("live");
  };
  es.onerror = () => {
    if (source !== es) return;
    set("lost");
    es.close();
    // EventSource hides the reason. A 401 here means the session ended.
    me().catch((err: { status?: number }) => {
      if (err.status === 401) invalidate((p) => p === "/overview" || p === "/devices");
    });
    const delay = Math.min(1000 * 2 ** retry++, 15_000);
    retryTimer = window.setTimeout(open, delay);
  };
  for (const [name, handle] of Object.entries(handlers)) {
    es.addEventListener(name, (msg) => {
      try {
        handle(JSON.parse((msg as MessageEvent<string>).data) as never);
      } catch {
        invalidate();
      }
    });
  }
}

export function startStream() {
  if (source) return;
  state = { status: "connecting", since: Date.now() };
  open();
}

export function stopStream() {
  clearTimeout(retryTimer);
  source?.close();
  source = null;
  retry = 0;
  everLive = false;
}

export function useStream(): StreamState {
  return useSyncExternalStore(
    subscribe,
    () => state,
  );
}

function subscribe(cb: () => void) {
  subs.add(cb);
  return () => subs.delete(cb);
}
