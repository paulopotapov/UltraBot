export const UNKNOWN = "Unknown";

const isNum = (v: unknown): v is number => typeof v === "number" && Number.isFinite(v);

export function num(v: number | null | undefined, digits = 0): string {
  return isNum(v) ? v.toLocaleString("en-GB", { minimumFractionDigits: digits, maximumFractionDigits: digits }) : UNKNOWN;
}

export function percent(v: number | null | undefined, digits = 1): string {
  return isNum(v) ? `${num(v, digits)}%` : UNKNOWN;
}

/** Availability is never rounded up to 100%, so a short outage stays visible. */
export function availability(v: number | null | undefined): string {
  if (!isNum(v)) return UNKNOWN;
  if (v >= 100) return "100%";
  return `${(Math.floor(v * 100) / 100).toFixed(2)}%`;
}

/** Says how much of a period a figure rests on, or nothing when that is all of it. */
export function coverage(measured: number | null | undefined): string {
  return isNum(measured) && measured > 0 && measured < 100 ? `Measured for ${availability(measured)} of the time` : "";
}

export function bytes(v: number | null | undefined): string {
  if (!isNum(v)) return UNKNOWN;
  const units = ["B", "KiB", "MiB", "GiB", "TiB"];
  let n = v;
  let i = 0;
  while (n >= 1024 && i < units.length - 1) {
    n /= 1024;
    i++;
  }
  return `${i === 0 || n >= 100 ? Math.round(n) : n.toFixed(1)} ${units[i] ?? "B"}`;
}

/** The server reports network rates in bits per second. */
export function bitrate(v: number | null | undefined): string {
  if (!isNum(v)) return UNKNOWN;
  if (v < 1000) return `${Math.round(v)} bit/s`;
  if (v < 1e6) return `${(v / 1e3).toFixed(1)} kbit/s`;
  return `${(v / 1e6).toFixed(1)} Mbit/s`;
}

export function ms(v: number | null | undefined): string {
  if (!isNum(v)) return UNKNOWN;
  if (v < 10) return `${Number(v.toFixed(1))} ms`;
  if (v < 1000) return `${Math.round(v)} ms`;
  // Whole seconds are settings; measured times keep their digits so columns compare.
  if (v < 60_000) return `${v % 1000 === 0 ? v / 1000 : (v / 1000).toFixed(v < 10_000 ? 2 : 1)} s`;
  const s = Math.round(v / 1000);
  if (s < 3600) return `${Math.floor(s / 60)} min${s % 60 ? ` ${s % 60} s` : ""}`;
  const m = Math.floor(s / 60);
  if (m < 2880) return `${Math.floor(m / 60)} h${m % 60 ? ` ${m % 60} min` : ""}`;
  return `${Math.floor(m / 1440)} days`;
}

const clockFmt = new Intl.DateTimeFormat("en-GB", { hour: "2-digit", minute: "2-digit", second: "2-digit" });
const dayFmt = new Intl.DateTimeFormat("en-GB", { day: "numeric", month: "short" });
const dayYearFmt = new Intl.DateTimeFormat("en-GB", { day: "numeric", month: "short", year: "numeric" });

export const clock = (t: number) => clockFmt.format(t);

/** Time today, otherwise date and time. */
export function when(t: number, now = Date.now()): string {
  const d = new Date(t);
  const n = new Date(now);
  if (d.toDateString() === n.toDateString()) return clock(t);
  return `${(d.getFullYear() === n.getFullYear() ? dayFmt : dayYearFmt).format(t)}, ${clock(t)}`;
}

export function parseTime(iso: string | null | undefined): number | null {
  if (!iso) return null;
  const t = Date.parse(iso);
  // Go's zero time means "not set".
  return Number.isNaN(t) || t <= 0 ? null : t;
}

export function between(a: string | null | undefined, b: string | null | undefined): number | null {
  const x = parseTime(a);
  const y = parseTime(b);
  return x === null || y === null ? null : y - x;
}

export function ago(t: number, now: number): string {
  const s = Math.max(0, Math.round((now - t) / 1000));
  if (s < 60) return `${s} s ago`;
  if (s < 3600) return `${Math.floor(s / 60)} min ago`;
  if (s < 172_800) return `${Math.floor(s / 3600)} h ago`;
  return `${Math.floor(s / 86_400)} days ago`;
}

export function plural(n: number, one: string, many = `${one}s`): string {
  return `${num(n)} ${n === 1 ? one : many}`;
}

/** Turns wire names such as "service.exited" or "process_kill" into words. */
export function words(s: string): string {
  const t = s.replace(/[._]/g, " ").replace(/\b(uv|cpu|rtt|id|pid|sha256|ip)\b/gi, (w) => w.toUpperCase()).trim();
  return t ? t.charAt(0).toUpperCase() + t.slice(1) : UNKNOWN;
}

export function compareVersions(a: string, b: string): number {
  const x = a.split(".").map(Number);
  const y = b.split(".").map(Number);
  for (let i = 0; i < 3; i++) {
    const d = (x[i] ?? 0) - (y[i] ?? 0);
    if (d) return d;
  }
  return 0;
}

export const shortId = (id: string) => (id.length > 12 ? id.slice(0, 8) : id);

const COMMAND_KINDS: Record<string, string> = { service: "Service control", get_logs: "Fetch logs", inject_fault: "Start fault", cancel_fault: "End fault", set_config: "Set configuration" };
export const commandKind = (kind: string): string => COMMAND_KINDS[kind] ?? words(kind);
