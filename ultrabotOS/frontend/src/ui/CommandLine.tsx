import type { Command } from "../api/types";
import { isDone } from "../api/commands";
import { between, ms, words } from "../lib/format";
import { StatusIcon, toneOf } from "./Status";
import { Time } from "./bits";

const WAIT: Record<string, string> = {
  pending: "queued on the server",
  sent: "sent to the device",
  accepted: "accepted by the device",
};

/** Says where a command is, using only the state the server reports. */
export function CommandLine({ command, verb }: { command: Command; verb: string }) {
  const took = between(command.created_at, command.finished_at);
  return (
    <span className="command-line" role="status">
      <StatusIcon tone={command.state === "pending" ? "active" : toneOf(command.state)} />
      <span>
        {isDone(command) ? (
          <>
            {verb} {command.state}
            {took !== null && ` in ${ms(took)}`} <span className="muted"><Time at={command.finished_at} /></span>
            {command.message && command.state !== "succeeded" && <span className="command-reason">{command.message}</span>}
          </>
        ) : (
          `${verb} ${WAIT[command.state] ?? words(command.state)}`
        )}
      </span>
    </span>
  );
}
