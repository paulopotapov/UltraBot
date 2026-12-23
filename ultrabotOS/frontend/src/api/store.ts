import { useCallback, useEffect, useSyncExternalStore } from "react";
import { ApiError, get } from "./client";

export interface Snapshot<T> {
  data: T | undefined;
  error: ApiError | undefined;
  loading: boolean;
  /** When the server last answered successfully. */
  updatedAt: number | undefined;
}

type Patch = (data: unknown) => unknown;

interface Entry {
  snap: Snapshot<unknown>;
  subs: Set<() => void>;
  inFlight: boolean;
  dirty: boolean;
  /** Stream changes that arrive while a fetch is in flight, replayed over its result. */
  pending: Patch[];
}

const EMPTY: Snapshot<unknown> = { data: undefined, error: undefined, loading: true, updatedAt: undefined };
const IDLE: Snapshot<unknown> = { ...EMPTY, loading: false };
const entries = new Map<string, Entry>();
let generation = 0;

function entry(path: string): Entry {
  let e = entries.get(path);
  if (!e) {
    e = { snap: EMPTY, subs: new Set(), inFlight: false, dirty: false, pending: [] };
    entries.set(path, e);
  }
  return e;
}

function commit(e: Entry, next: Partial<Snapshot<unknown>>) {
  e.snap = { ...e.snap, ...next };
  e.subs.forEach((s) => s());
}

export async function refetch(path: string): Promise<void> {
  const e = entry(path);
  if (e.inFlight) {
    e.dirty = true;
    return;
  }
  const gen = generation;
  e.inFlight = true;
  e.pending = [];
  if (e.snap.data === undefined) commit(e, { loading: true });
  try {
    let data = await get<unknown>(path);
    if (gen !== generation) return;
    for (const p of e.pending) data = p(data);
    commit(e, { data, error: undefined, loading: false, updatedAt: Date.now() });
  } catch (err) {
    if (gen !== generation) return;
    const error = err instanceof ApiError ? err : new ApiError(0, "client", "The dashboard could not read the reply.");
    commit(e, { error, loading: false });
  } finally {
    e.inFlight = false;
    e.pending = [];
    if (e.dirty && gen === generation) {
      e.dirty = false;
      if (e.subs.size > 0) void refetch(path);
    }
  }
}

/** Refetches what is on screen and forgets the rest, so nothing stale is shown later. */
export function invalidate(match: (path: string) => boolean = () => true) {
  for (const [path, e] of entries) {
    if (!match(path)) continue;
    if (e.subs.size > 0) void refetch(path);
    else if (!e.inFlight) entries.delete(path);
  }
}

const timers = new Map<string, number>();

/** Collapses bursts of stream messages into one refetch per interval. */
export function invalidateSoon(prefix: string, ms: number) {
  if (timers.has(prefix)) return;
  timers.set(
    prefix,
    window.setTimeout(() => {
      timers.delete(prefix);
      invalidate((p) => p === prefix || p.startsWith(prefix + "?") || p.startsWith(prefix + "/"));
    }, ms),
  );
}

export function patch(path: string, fn: Patch) {
  const e = entries.get(path);
  if (!e) return;
  if (e.inFlight) e.pending.push(fn);
  if (e.snap.data !== undefined) commit(e, { data: fn(e.snap.data) });
}

export function patchAll(match: (path: string) => boolean, fn: Patch) {
  for (const path of entries.keys()) if (match(path)) patch(path, fn);
}

export function seed(path: string, data: unknown) {
  commit(entry(path), { data, error: undefined, loading: false, updatedAt: Date.now() });
}

export function clearStore() {
  generation++;
  timers.forEach((t) => clearTimeout(t));
  timers.clear();
  for (const e of entries.values()) e.snap = EMPTY;
  entries.clear();
}

const noop = () => undefined;

/** Reads what another component keeps loaded, without fetching. */
export function usePeek<T>(path: string): T | undefined {
  const subscribe = useCallback(
    (cb: () => void) => {
      const e = entry(path);
      e.subs.add(cb);
      return () => e.subs.delete(cb);
    },
    [path],
  );
  return useSyncExternalStore(subscribe, () => entries.get(path)?.snap.data) as T | undefined;
}

export function useQuery<T>(path: string | null, refetchMs = 30_000): Snapshot<T> {
  const subscribe = useCallback(
    (cb: () => void) => {
      if (!path) return noop;
      const e = entry(path);
      e.subs.add(cb);
      return () => e.subs.delete(cb);
    },
    [path],
  );
  const snap = useSyncExternalStore(
    subscribe,
    () => (path ? (entries.get(path)?.snap ?? EMPTY) : IDLE),
  );
  useEffect(() => {
    if (!path) return;
    const { snap: now, inFlight } = entry(path);
    if (!inFlight && (now.updatedAt === undefined || Date.now() - now.updatedAt > 1000)) void refetch(path);
    if (refetchMs <= 0) return;
    const t = window.setInterval(() => {
      if (document.visibilityState === "visible" && !entry(path).inFlight) void refetch(path);
    }, refetchMs);
    return () => clearInterval(t);
  }, [path, refetchMs]);
  return snap as Snapshot<T>;
}
