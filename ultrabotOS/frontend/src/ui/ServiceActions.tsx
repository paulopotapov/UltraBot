import { isDone, sendCommand, useLastCommand } from "../api/commands";
import type { Device, ServiceStatus } from "../api/types";
import { useCan } from "../lib/session";
import { Button, ErrorNotice, useAction, VirtualTag } from "./bits";
import { CommandLine } from "./CommandLine";
import { ConfirmDialog } from "./Dialog";

export type Op = "start" | "stop" | "restart";
const LABEL: Record<Op, string> = { start: "Start", stop: "Stop", restart: "Restart" };
const BUSY: Record<Op, string> = { start: "Starting", stop: "Stopping", restart: "Restarting" };

/** What someone is asked about. It keeps the last known row, so an update that removes the row does not remove the question. */
export interface ServiceAsk {
  op: Op;
  device: Device;
  service: ServiceStatus;
}

const lastOp = new Map<string, Op>();

const slotOf = (device: Device, service: ServiceStatus) => `${device.id}/${service.name}`;

async function send(op: Op, device: Device, service: ServiceStatus) {
  const slot = slotOf(device, service);
  await sendCommand(slot, `/devices/${encodeURIComponent(device.id)}/services/${encodeURIComponent(service.name)}/${op}`);
  lastOp.set(slot, op);
}

/** The buttons. The question is asked by a ServiceConfirm outside any table, because rows move and vanish with live updates. */
export function ServiceActions({ device, service, onAsk }: { device: Device; service: ServiceStatus; onAsk: (ask: ServiceAsk) => void }) {
  const can = useCan("operator");
  const slot = slotOf(device, service);
  const command = useLastCommand(slot);
  const act = useAction();
  const waiting = act.busy || (command !== undefined && !isDone(command));

  const op = lastOp.get(slot);
  if (!can) return null;
  const off = service.state === "stopped";
  return (
    <div className="service-actions">
      <div className="button-row">
        {off ? (
          <Button disabled={waiting} onClick={() => void act.run(() => send("start", device, service))}>
            Start<span className="sr-only"> {slot}</span>
          </Button>
        ) : (
          <>
            <Button disabled={waiting} onClick={() => onAsk({ op: "restart", device, service })}>
              Restart<span className="sr-only"> {slot}</span>
            </Button>
            <Button disabled={waiting} onClick={() => onAsk({ op: "stop", device, service })}>
              Stop<span className="sr-only"> {slot}</span>
            </Button>
          </>
        )}
      </div>
      {act.error !== null && <ErrorNotice error={act.error} title="Not sent" />}
      {command && <CommandLine command={command} verb={op ? LABEL[op] : "Command"} />}
    </div>
  );
}

export function ServiceConfirm({ ask, onClose }: { ask: ServiceAsk; onClose: () => void }) {
  const { op, device, service } = ask;
  return (
    <ConfirmDialog
      title={`${LABEL[op]} ${service.name} on ${device.id}?`}
      action={`${LABEL[op]} ${service.name}`}
      busyLabel={BUSY[op]}
      onConfirm={() => send(op, device, service)}
      onClose={onClose}
    >
      <p>
        <strong>{device.display_name || device.id}</strong> {device.virtual && <VirtualTag />}
      </p>
      <p>
        {op === "stop"
          ? "The service stays stopped until someone starts it. Services that depend on it may stop working."
          : "The service is unavailable while it restarts. Services that depend on it may be affected."}
      </p>
      {device.status !== "online" && <p>This device is offline. The command waits on the server and expires if the device does not return in time.</p>}
    </ConfirmDialog>
  );
}
