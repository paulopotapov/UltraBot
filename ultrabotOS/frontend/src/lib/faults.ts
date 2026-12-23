import type { ExperimentKind } from "../api/types";

export interface FaultSpec {
  label: string;
  does: string;
  service?: boolean;
  /** The fault lasts for a time the operator chooses. */
  timed?: { default: number; min: number; max: number };
  magnitude?: { label: string; unit: string; default: number; min: number; max: number };
  /** Hits the server, and through it every device, so there is no device to choose. */
  fleetwide?: boolean;
  expects: string;
}

/** The server refuses network, CPU and memory faults under 5 s, because they could fall between two measurements. */
const timed = (seconds: number, min = 1) => ({ default: seconds, min, max: 120 });

export const FAULTS: Record<ExperimentKind, FaultSpec> = {
  process_kill: {
    label: "Kill a process",
    does: "Ends one service process without warning.",
    service: true,
    expects: "The supervisor notices the exit and restarts the service.",
  },
  process_hang: {
    label: "Hang a process",
    does: "Freezes one service process so that it stops answering.",
    service: true,
    timed: timed(20),
    expects: "Health checks fail, then the watchdog kills and restarts the service.",
  },
  network_loss: {
    label: "Lose the network",
    does: "Cuts the link between the device and the server.",
    timed: timed(15, 5),
    expects: "The server marks the device offline. The device reconnects by itself.",
  },
  network_delay: {
    label: "Slow the network",
    does: "Adds delay to the link between the device and the server.",
    timed: timed(20, 5),
    magnitude: { label: "Added delay", unit: "ms", default: 300, min: 1, max: 5000 },
    expects: "The round trip time rises and later returns to normal.",
  },
  cpu_stress: {
    label: "Load the CPU",
    does: "Runs a load inside the device.",
    timed: timed(20, 5),
    magnitude: { label: "CPU load, 100% is one core", unit: "%", default: 80, min: 1, max: 200 },
    expects: "CPU use rises and later returns to normal.",
  },
  memory_pressure: {
    label: "Use up memory",
    does: "Holds memory inside the device.",
    timed: timed(20, 5),
    magnitude: { label: "Memory to hold", unit: "MiB", default: 128, min: 1, max: 256 },
    expects: "Memory use rises and later returns to normal.",
  },
  sensor_disconnect: {
    label: "Disconnect the simulated sensors",
    does: "Makes the sensor simulator stop sending readings.",
    timed: timed(15),
    expects: "The device reports the sensors as disconnected, then reconnected.",
  },
  corrupted_artifact: {
    label: "Corrupt a download",
    does: "Deploys a good release, but damages the files on their way to this device.",
    expects: "The device rejects the release and keeps its current version.",
  },
  failed_startup: {
    label: "Deploy a release that cannot start",
    does: "Deploys a signed release whose critical service exits at start-up.",
    expects: "The device rolls back to its previous version.",
  },
  server_interruption: {
    label: "Interrupt the server",
    does: "Stops the fleet server for the whole fleet, this dashboard included.",
    timed: timed(20),
    fleetwide: true,
    expects: "The server returns and every device that was online reconnects.",
  },
};

export const KINDS = Object.keys(FAULTS) as ExperimentKind[];
export const faultLabel = (kind: string): string => FAULTS[kind as ExperimentKind]?.label ?? kind.replaceAll("_", " ");

export function magnitudeText(kind: string, v: number | null | undefined): string {
  const m = FAULTS[kind as ExperimentKind]?.magnitude;
  if (!m) return "Not used";
  return v ? `${v} ${m.unit}` : "Unknown";
}
