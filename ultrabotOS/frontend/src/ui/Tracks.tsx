import type { DeploymentTarget, Experiment, TargetState } from "../api/types";
import { between, ms, parseTime } from "../lib/format";
import { StatusIcon, State, toneOf } from "./Status";
import { Time } from "./bits";

export const STATIONS = ["Verify", "Download", "Install", "Switch", "Health"] as const;

const ORDER: TargetState[] = ["verifying", "downloading", "installing", "switching", "health_check"];

export type Station = "done" | "now" | "ahead" | "unrecorded";

/**
 * What the target's state proves about each step. The contract reports only the
 * final state of a failed target, so steps it does not prove stay "unrecorded".
 */
export function stations(state: TargetState): Station[] {
  const at = ORDER.indexOf(state);
  if (at >= 0) return ORDER.map((_, i) => (i < at ? "done" : i === at ? "now" : "ahead"));
  switch (state) {
    case "succeeded":
      return ORDER.map(() => "done");
    case "rejected":
      // Signature, compatibility and checksum are all checked before installing.
      return ["unrecorded", "unrecorded", "ahead", "ahead", "ahead"];
    case "rolling_back":
    case "rolled_back":
    case "failed":
      return ORDER.map(() => "unrecorded");
    default:
      return ORDER.map(() => "ahead");
  }
}

const SAY: Record<Station, string> = { done: "done", now: "in progress", ahead: "not reached", unrecorded: "not recorded" };

/** One device's way through a release, drawn as stops on a line. */
export function PhaseTrack({ target }: { target: DeploymentTarget }) {
  const steps = stations(target.state);
  return (
    <div className={`track track-${toneOf(target.state)}`}>
      <ol>
        {steps.map((s, i) => (
          <li key={STATIONS[i]} className={`stop stop-${s}`} title={`${STATIONS[i]}: ${SAY[s]}`}>
            {STATIONS[i]}
            <span className="sr-only"> {SAY[s]}</span>
          </li>
        ))}
      </ol>
      <State value={target.state} />
    </div>
  );
}

interface Mark {
  name: string;
  at: string | null;
  note?: string | undefined;
}

/** The observed moments of one experiment, on a scale of real elapsed time. */
export function ExperimentTrack({ run }: { run: Experiment }) {
  const marks: Mark[] = [
    { name: "Started", at: run.started_at },
    { name: "Fault injected", at: run.injected_at },
    { name: "Detected", at: run.detected_at, note: run.detection_ms === null ? undefined : `${ms(run.detection_ms)} to detect` },
    { name: "Fault cleared", at: run.cleared_at },
    { name: "Recovered", at: run.recovered_at, note: run.recovery_ms === null ? undefined : `${ms(run.recovery_ms)} to recover` },
  ];
  const times = marks.map((m) => parseTime(m.at)).filter((t): t is number => t !== null);
  const start = Math.min(...times);
  const span = Math.max(...times) - start;
  return (
    <div className="moments">
      {times.length > 1 && span > 0 && (
        <svg className="moments-scale" viewBox="0 0 1000 28" preserveAspectRatio="none" aria-hidden="true">
          <line x1="6" x2="994" y1="14" y2="14" />
          {marks.map((m) => {
            const t = parseTime(m.at);
            if (t === null) return null;
            const x = 6 + ((t - start) / span) * 988;
            return <line key={m.name} className="moment-tick" x1={x} x2={x} y1="4" y2="24" />;
          })}
        </svg>
      )}
      <ol>
        {marks.map((m) => {
          const since = between(run.started_at, m.at);
          return (
            <li key={m.name}>
              <StatusIcon tone={m.at ? "active" : "unknown"} />
              <strong>{m.name}</strong>
              {m.at ? <Time at={m.at} /> : <span className="muted">{run.state === "running" ? "Not yet observed" : "Not observed"}</span>}
              {since !== null && since > 0 && (
                <span className="muted">{ms(since)} after start</span>
              )}
              {m.note && <span>{m.note}</span>}
            </li>
          );
        })}
      </ol>
    </div>
  );
}
