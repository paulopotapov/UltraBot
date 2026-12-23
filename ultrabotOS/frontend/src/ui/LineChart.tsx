import { useEffect, useRef, useState, type KeyboardEvent, type PointerEvent, type ReactNode } from "react";
import { UNKNOWN, when } from "../lib/format";
import { Button } from "./bits";

export interface Series {
  name: string;
  slot: 1 | 2 | 3;
  values: (number | null)[];
}

interface Props {
  title: string;
  tags?: ReactNode;
  times: number[];
  series: Series[];
  domain: [number, number];
  format: (v: number) => string;
  /** Tick unit base: bytes use 1024. */
  base?: 1000 | 1024;
  max?: number | undefined;
  limit?: { name: string; value: number } | undefined;
  /** Draw separate columns instead of a line, for values that belong to single events. */
  mark?: "line" | "stem";
}

const H = 148;
const PAD = { top: 10, right: 12, bottom: 22, left: 62 };

export function useWidth(): [React.RefObject<HTMLDivElement | null>, number] {
  const ref = useRef<HTMLDivElement>(null);
  const [w, setW] = useState(0);
  useEffect(() => {
    const el = ref.current;
    if (!el) return;
    const ro = new ResizeObserver(([e]) => e && setW(Math.floor(e.contentRect.width)));
    ro.observe(el);
    return () => ro.disconnect();
  }, []);
  return [ref, w];
}

export function niceMax(max: number, base: 1000 | 1024): { top: number; step: number } {
  if (max <= 0) return { top: 1, step: 1 };
  const unit = base === 1024 ? 1024 ** Math.max(0, Math.floor(Math.log(max) / Math.log(1024))) : 1;
  const raw = max / unit / 3;
  const mag = 10 ** Math.floor(Math.log10(raw));
  const step = ([1, 2, 2.5, 5, 10].find((s) => s * mag >= raw - 1e-9) ?? 10) * mag * unit;
  return { top: Math.ceil(max / step - 1e-9) * step, step };
}

const STEPS = [10, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10_800, 21_600, 43_200, 86_400].map((s) => s * 1000);

export function timeTicks([from, to]: [number, number], width: number): { t: number; label: string }[] {
  const want = Math.max(2, Math.floor(width / 90));
  const step = STEPS.find((s) => (to - from) / s <= want) ?? 86_400_000;
  // Align to local wall-clock marks rather than UTC ones.
  const shift = new Date(from).getTimezoneOffset() * 60_000;
  const out = [];
  for (let t = Math.ceil((from - shift) / step) * step + shift; t <= to; t += step) {
    const d = new Date(t);
    const label =
      step >= 86_400_000
        ? d.toLocaleDateString("en-GB", { day: "numeric", month: "short" })
        : d.toLocaleTimeString("en-GB", { hour: "2-digit", minute: "2-digit", ...(step < 60_000 ? { second: "2-digit" } : {}) });
    out.push({ t, label });
  }
  return out;
}

/** The usual spacing between points, so that a longer silence is drawn as a gap. */
export function gapLimit(times: number[]): number {
  const d = times.slice(1).map((t, i) => t - (times[i] ?? t));
  if (d.length === 0) return Infinity;
  d.sort((a, b) => a - b);
  return (d[Math.floor(d.length / 2)] ?? 0) * 3 + 500;
}

export function segments(times: number[], values: (number | null)[], limit: number): number[][] {
  const out: number[][] = [];
  let run: number[] = [];
  times.forEach((t, i) => {
    const prev = run[run.length - 1];
    if (values[i] === null || values[i] === undefined) {
      if (run.length) out.push(run);
      run = [];
      return;
    }
    if (prev !== undefined && t - (times[prev] ?? t) > limit) {
      out.push(run);
      run = [];
    }
    run.push(i);
  });
  if (run.length) out.push(run);
  return out;
}

export function LineChart({ title, tags, times, series, domain, format, base = 1000, max, limit, mark = "line" }: Props) {
  const [ref, width] = useWidth();
  const [hover, setHover] = useState<number | null>(null);
  const [table, setTable] = useState(false);

  const all = series.flatMap((s) => s.values.filter((_, i) => (times[i] ?? 0) >= domain[0])).filter((v): v is number => v !== null && v !== undefined);
  const peak = Math.max(0, ...all, limit?.value ?? 0);
  const { top, step } = max !== undefined ? { top: max, step: max / 4 } : niceMax(peak, base);
  const [from, to] = domain;
  const w = Math.max(0, width - PAD.left - PAD.right);
  const h = H - PAD.top - PAD.bottom;
  const x = (t: number) => PAD.left + ((t - from) / (to - from)) * w;
  const y = (v: number) => PAD.top + h - (Math.min(v, top) / top) * h;
  const has = (i: number) => series.some((s) => s.values[i] !== null && s.values[i] !== undefined);
  const inside = (i: number) => (times[i] ?? 0) >= from && (times[i] ?? 0) <= to;
  const usable = times.map((_, i) => i).filter((i) => has(i) && inside(i));
  const gap = mark === "stem" ? 0 : gapLimit(times);

  const gaps: [number, number][] = [];
  if (mark === "line" && usable.length > 0) {
    let last = from;
    for (const i of usable) {
      const t = times[i] ?? 0;
      if (t - last > Math.max(gap, (to - from) / 100)) gaps.push([last, t]);
      last = t;
    }
    if (to - last > Math.max(gap, (to - from) / 40)) gaps.push([last, to]);
  }

  const ticks: number[] = [];
  for (let v = 0; v <= top + step / 1000; v += step) ticks.push(v);

  const latest = usable[usable.length - 1];
  const at = hover !== null && usable.includes(hover) ? hover : null;

  const move = (e: PointerEvent<HTMLDivElement>) => {
    const t = from + ((e.clientX - e.currentTarget.getBoundingClientRect().left - PAD.left) / w) * (to - from);
    let best: number | null = null;
    for (const i of usable) if (best === null || Math.abs((times[i] ?? 0) - t) < Math.abs((times[best] ?? 0) - t)) best = i;
    setHover(best);
  };
  const key = (e: KeyboardEvent) => {
    const pos = at === null ? usable.length : usable.indexOf(at);
    const next = { ArrowLeft: pos - 1, ArrowRight: pos + 1, Home: 0, End: usable.length - 1 }[e.key];
    if (e.key === "Escape") setHover(null);
    if (next === undefined) return;
    e.preventDefault();
    setHover(usable[Math.max(0, Math.min(usable.length - 1, next))] ?? null);
  };
  const read = (s: Series, i: number) => {
    const v = s.values[i];
    return v === null || v === undefined ? UNKNOWN : format(v);
  };
  const tipX = at === null ? 0 : x(times[at] ?? 0);

  return (
    <figure className="chart">
      <figcaption>
        <span className="chart-title">
          {title} {tags}
        </span>
        {latest !== undefined && mark === "line" && (
          <span className="chart-latest">
            {series.map((s) => (series.length > 1 ? `${s.name} ${read(s, latest)}` : read(s, latest))).join(", ")} <span className="muted">at {when(times[latest] ?? 0)}</span>
          </span>
        )}
        {usable.length > 0 && (
          <Button kind="quiet" aria-pressed={table} onClick={() => setTable(!table)}>
            Table<span className="sr-only"> of {title}</span>
          </Button>
        )}
      </figcaption>
      {series.length > 1 && !table && (
        <ul className="legend">
          {series.map((s) => (
            <li key={s.name}>
              <i className={`key key-${s.slot}`} /> {s.name}
            </li>
          ))}
        </ul>
      )}
      <div ref={ref} className="chart-body">
        {usable.length === 0 ? (
          <p className="chart-none">No data in this period.</p>
        ) : table ? (
          <div className="chart-table" tabIndex={0} role="group" aria-label={`${title}, values`}>
            <table>
              <thead>
                <tr>
                  <th scope="col">Time</th>
                  {series.map((s) => (
                    <th key={s.name} scope="col" className="numeric">
                      {s.name}
                    </th>
                  ))}
                </tr>
              </thead>
              <tbody>
                {[...usable].reverse().map((i) => (
                  <tr key={i}>
                    <td>{when(times[i] ?? 0)}</td>
                    {series.map((s) => (
                      <td key={s.name} className="numeric">
                        {read(s, i)}
                      </td>
                    ))}
                  </tr>
                ))}
              </tbody>
            </table>
            {limit && (
              <p>
                {limit.name}: {format(limit.value)}
              </p>
            )}
          </div>
        ) : (
          width > 0 && (
            <div
              className="plot"
              role="group"
              tabIndex={0}
              aria-label={`${title}. ${usable.length} points. Use the arrow keys to read values, or the Table button.`}
              onPointerMove={move}
              onPointerLeave={() => setHover(null)}
              onBlur={() => setHover(null)}
              onKeyDown={key}
            >
              <svg width={width} height={H} aria-hidden="true">
                {ticks.map((v) => (
                  <g key={v}>
                    <line className={v === 0 ? "axis" : "grid"} x1={PAD.left} x2={PAD.left + w} y1={y(v)} y2={y(v)} />
                    <text className="tick" x={PAD.left - 8} y={y(v) + 4} textAnchor="end">
                      {format(v).replace(/\.0+(?=\D|$)/, "")}
                    </text>
                  </g>
                ))}
                {timeTicks(domain, w).map(({ t, label }) => (
                  <text key={t} className="tick" x={Math.min(x(t), width - 16)} y={H - 5} textAnchor="middle">
                    {label}
                  </text>
                ))}
                {gaps.map(([a, b]) => (
                  <g key={a}>
                    <rect className="gap" x={x(a)} y={PAD.top} width={Math.max(0, x(b) - x(a))} height={h} />
                    {x(b) - x(a) > 48 && (
                      <text className="tick" x={(x(a) + x(b)) / 2} y={PAD.top + h / 2 + 4} textAnchor="middle">
                        No data
                      </text>
                    )}
                  </g>
                ))}
                {limit && (
                  <g>
                    <line className="limit" x1={PAD.left} x2={PAD.left + w} y1={y(limit.value)} y2={y(limit.value)} />
                    <text className="tick" x={PAD.left + w} y={y(limit.value) + 13} textAnchor="end">
                      {limit.name} {format(limit.value)}
                    </text>
                  </g>
                )}
                {series.map((s) =>
                  mark === "stem"
                    ? usable.map((i) => {
                        const v = s.values[i];
                        if (v === null || v === undefined) return null;
                        const px = x(times[i] ?? 0);
                        return (
                          <g key={i} className={`series-${s.slot}`}>
                            <line className="line" x1={px} x2={px} y1={y(0)} y2={y(v)} />
                            <circle className="dot stem-end" cx={px} cy={y(v)} r={4} />
                          </g>
                        );
                      })
                    : segments(times, s.values.map((v, i) => (inside(i) ? v : null)), gap).map((run) => {
                        const pts = run.map((i) => [x(times[i] ?? 0), y(s.values[i] ?? 0)] as const);
                        const [first] = pts;
                        return pts.length === 1 && first ? (
                          <circle key={`${s.name}${run[0]}`} className={`dot series-${s.slot}`} cx={first[0]} cy={first[1]} r={2.5} />
                        ) : (
                          <polyline
                            key={`${s.name}${run[0]}`}
                            className={`line series-${s.slot}`}
                            points={pts.map(([a, b]) => `${a.toFixed(1)},${b.toFixed(1)}`).join(" ")}
                          />
                        );
                      }),
                )}
                {at !== null && (
                  <g>
                    <line className="crosshair" x1={tipX} x2={tipX} y1={PAD.top} y2={PAD.top + h} />
                    {series.map((s) => {
                      const v = s.values[at];
                      return v === null || v === undefined ? null : (
                        <circle key={s.name} className={`dot series-${s.slot}`} cx={tipX} cy={y(v)} r={4} />
                      );
                    })}
                  </g>
                )}
              </svg>
              <div
                className="tooltip"
                role="status"
                hidden={at === null}
                style={tipX > width / 2 ? { right: width - tipX + 10 } : { left: tipX + 10 }}
              >
                {at !== null && (
                  <>
                    <div className="muted">{when(times[at] ?? 0)}</div>
                    {series.map((s) => (
                      <div key={s.name}>
                        <i className={`key key-${s.slot}`} /> <strong>{read(s, at)}</strong> {s.name}
                      </div>
                    ))}
                  </>
                )}
              </div>
            </div>
          )
        )}
      </div>
    </figure>
  );
}
