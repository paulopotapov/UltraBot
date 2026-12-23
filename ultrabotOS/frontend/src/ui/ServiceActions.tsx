import { useState } from "react";
import { isDone, sendCommand, useLastCommand } from "../api/commands";
import type { Device, ServiceStatus } from "../api/types";
import { useCan } from "../lib/session";
import { Button, ErrorNotice, useAction, VirtualTag } from "./bits";
import { CommandLine } from "./CommandLine";
import { ConfirmDialog } from "./Dialog";

type Op = "start" | "stop" | "restart";
const LABEL: Record<Op, string> = { start: "Start", stop: "Stop", restart: "Restart" };
const BUSY: Record<Op, string> = { start: "Starting", stop: "Stopping", restart: "Restarting" };

const lastOp = new Map<string, Op>();

export function ServiceActions({ device, service }: { device: Device; service: ServiceStatus }) {
  const can = useCan("operator");
  const slot = `${device.id}/${service.name}`;
  const command = useLastCommand(slot);
  const act = useAction();
  const [ask, setAsk] = useState<Op | null>(null);
  const waiting = act.busy || (command !== undefined && !isDone(command));

  const send = async (op: Op) => {
    await sendCommand(slot, `/devices/${encodeURIComponent(device.id)}/services/${encodeURIComponent(service.name)}/${op}`);
    lastOp.set(slot, op);
  };
  const op = lastOp.get(slot);
  if (!can) return null;
  const off = service.state === "stopped";
  return (
    <div className="service-actions">
      <div className="button-row">
        {off ? (
          <Button disabled={waiting} onClick={() => void act.run(() => send("start"))}>
            Start<span className="sr-only"> {slot}</span>
          </Button>
        ) : (
          <>
            <Button disabled={waiting} onClick={() => setAsk("restart")}>
              Restart<span className="sr-only"> {slot}</span>
            </Button>
            <Button disabled={waiting} onClick={() => setAsk("stop")}>
              Stop<span className="sr-only"> {slot}</span>
            </Button>
          </>
        )}
      </div>
      {act.error !== null && <ErrorNotice error={act.error} title="Not sent" />}
      {command && <CommandLine command={command} verb={op ? LABEL[op] : "Command"} />}
      {ask && (
        <ConfirmDialog
          title={`${LABEL[ask]} ${service.name} on ${device.id}?`}
          action={`${LABEL[ask]} ${service.name}`}
          busyLabel={BUSY[ask]}
          onConfirm={() => send(ask)}
          onClose={() => setAsk(null)}
        >
          <p>
            <strong>{device.display_name || device.id}</strong> {device.virtual && <VirtualTag />}
          </p>
          <p>
            {ask === "stop"
              ? "The service stays stopped until someone starts it. Services that depend on it may stop working."
              : "The service is unavailable while it restarts. Services that depend on it may be affected."}
          </p>
          {device.status !== "online" && <p>This device is offline. The command waits on the server and expires if the device does not return in time.</p>}
        </ConfirmDialog>
      )}
    </div>
  );
}
