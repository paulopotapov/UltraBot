import type { Items } from "../api/shapes";
import { usePeek } from "../api/store";
import type { Device } from "../api/types";
import { Link } from "../lib/router";
import { VirtualTag } from "./bits";

/** Names a device and marks it when the server's record says it is virtual. */
export function DeviceLink({ id, plain = false }: { id: string; plain?: boolean }) {
  // The shell keeps this list loaded on every page.
  const virtual = usePeek<Items<Device>>("/devices")?.items?.find((d) => d.id === id)?.virtual;
  return (
    <>
      {plain ? id : <Link to={`/devices/${encodeURIComponent(id)}`}>{id}</Link>} {virtual && <VirtualTag />}
    </>
  );
}
