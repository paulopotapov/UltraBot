import { useQuery } from "../api/store";
import type { TelemetryPoint } from "../api/types";
import { useNow } from "../lib/clock";
import { bitrate, bytes, ms, percent } from "../lib/format";
import { LineChart, type Series } from "./LineChart";
import { Loaded } from "./bits";

export const RANGES: Record<string, [string, number]> = {
  "5m": ["Last 5 minutes", 300_000],
  "15m": ["Last 15 minutes", 900_000],
  "1h": ["Last hour", 3_600_000],
  "6h": ["Last 6 hours", 21_600_000],
  "24h": ["Last 24 hours", 86_400_000],
};

export const RANGE_OPTIONS = Object.entries(RANGES).map(([k, [label]]): [string, string] => [k, label]);

type Key = Exclude<keyof TelemetryPoint, "at">;

export function TelemetryCharts({ deviceId, range }: { deviceId: string; range: string }) {
  const q = useQuery<{ points: TelemetryPoint[] | null }>(`/devices/${encodeURIComponent(deviceId)}/telemetry?range=${range}`, 10_000);
  const now = useNow();
  return (
    <Loaded query={q} what="telemetry">
      {(d) => {
        const points = [...(d.points ?? [])].sort((a, b) => a.at.localeCompare(b.at));
        // Moves with the clock, so missing recent data shows as a growing gap.
        const to = Math.floor(now / 5000) * 5000 + 5000;
        const domain: [number, number] = [to - (RANGES[range]?.[1] ?? 900_000), to];
        const times = points.map((p) => Date.parse(p.at));
        const s = (name: string, slot: Series["slot"], key: Key): Series => ({ name, slot, values: points.map((p) => p[key] ?? null) });
        const last = points[points.length - 1];
        const lim = last?.mem_limit_bytes;
        const disk = last?.disk_total_bytes;
        return (
          <div className="charts">
            <LineChart title="CPU, 100% is one core" times={times} domain={domain} format={(v) => percent(v, v < 10 ? 1 : 0)} series={[s("CPU", 1, "cpu_percent")]} />
            <LineChart
              title="Memory used"
              times={times}
              domain={domain}
              base={1024}
              format={bytes}
              series={[s("Memory", 1, "mem_used_bytes")]}
              limit={lim ? { name: "Limit", value: lim } : undefined}
            />
            <LineChart title="Round trip to server" times={times} domain={domain} format={ms} series={[s("Round trip", 1, "rtt_ms")]} />
            <LineChart title="Network" times={times} domain={domain} format={bitrate} series={[s("Received", 1, "rx_bps"), s("Sent", 2, "tx_bps")]} />
            <LineChart
              title={disk ? `Disk used, of ${bytes(disk)}` : "Disk used"}
              times={times}
              domain={domain}
              base={1024}
              format={bytes}
              series={[s("Disk", 1, "disk_used_bytes")]}
            />
          </div>
        );
      }}
    </Loaded>
  );
}
