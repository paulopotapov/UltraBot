import { useState } from "react";
import { post, request } from "../api/client";
import type { Items } from "../api/shapes";
import { refetch, useQuery } from "../api/store";
import type { Device, Group } from "../api/types";
import { plural } from "../lib/format";
import { useParam } from "../lib/router";
import { useCan } from "../lib/session";
import { ConfirmDialog, Dialog } from "../ui/Dialog";
import { DeviceTable } from "../ui/DeviceTable";
import { Button, Code, CopyButton, ErrorNotice, Field, Loaded, Notice, PageHead, RoleNote, Select, Time, useAction } from "../ui/bits";

export function Devices() {
  const q = useQuery<Items<Device>>("/devices");
  const groups = useQuery<Items<Group>>("/groups");
  const [text, setText] = useParam("q");
  const [group, setGroup] = useParam("group");
  const [status, setStatus] = useParam("status");
  const [health, setHealth] = useParam("health");
  const [open, setOpen] = useState<"enroll" | "groups" | null>(null);
  const operator = useCan("operator");
  const admin = useCan("admin");
  const names = (groups.data?.items ?? []).map((g) => g.name);

  return (
    <>
      <PageHead
        title="Devices"
        tools={
          <>
            {operator && <Button onClick={() => setOpen("groups")}>Manage groups</Button>}
            {admin && (
              <Button kind="primary" onClick={() => setOpen("enroll")}>
                Enroll a device
              </Button>
            )}
          </>
        }
      />
      <RoleNote need="admin" to="enroll devices" />
      <div className="filters">
        <Field label="Find">{(ids) => <input {...ids} type="search" value={text} placeholder="ID or name" onChange={(e) => setText(e.target.value)} />}</Field>
        <Select label="Group" value={group} onChange={setGroup} options={[["", "Any group"], ...names.map((n): [string, string] => [n, n])]} />
        <Select
          label="Connection"
          value={status}
          onChange={setStatus}
          options={[["", "Any connection"], ["online", "Online"], ["offline", "Offline"], ["never", "Never connected"], ["revoked", "Revoked"]]}
        />
        <Select
          label="Health"
          value={health}
          onChange={setHealth}
          options={[["", "Any health"], ["healthy", "Healthy"], ["degraded", "Degraded"], ["failed", "Failed"], ["unknown", "Unknown"]]}
        />
      </div>
      <Loaded query={q} what="devices">
        {(d) => {
          const all = (d.items ?? []).filter((x) => !!x.revoked_at === (status === "revoked"));
          const needle = text.trim().toLowerCase();
          const rows = all.filter(
            (x) =>
              (!needle || x.id.includes(needle) || (x.display_name ?? "").toLowerCase().includes(needle)) &&
              (!group || x.group === group) &&
              (!status || status === "revoked" || x.status === status) &&
              (!health || x.health === health),
          );
          return (
            <>
              <p className="count" role="status">
                {rows.length === all.length ? plural(all.length, "device") : `${rows.length} of ${plural(all.length, "device")}`}
              </p>
              <DeviceTable rows={rows} empty={status === "revoked" ? "No revoked device matches." : all.length === 0 ? "No device has been enrolled yet. An admin can create an enrollment token to add one." : "No device matches these filters."} />
            </>
          );
        }}
      </Loaded>
      {open === "enroll" && <Enroll groups={names} onClose={() => setOpen(null)} />}
      {open === "groups" && <Groups devices={q.data?.items ?? []} groups={names} onClose={() => setOpen(null)} />}
    </>
  );
}

interface Token {
  token: string;
  expires_at?: string | null;
}

function Enroll({ groups, onClose }: { groups: string[]; onClose: () => void }) {
  const [id, setId] = useState("");
  const [virtual, setVirtual] = useState(true);
  const [group, setGroup] = useState("");
  const [ttl, setTtl] = useState("3600");
  const [token, setToken] = useState<Token | null>(null);
  const act = useAction();
  const valid = /^[a-z0-9][a-z0-9-]{2,62}$/.test(id);

  if (token) {
    return (
      <Dialog title={`Enrollment token for ${id}`} onClose={onClose}>
        <Notice tone="warn" title="Copy this token now">
          The server shows it once. It enrolls one device and then stops working.
        </Notice>
        <p className="secret">
          <Code>{token.token}</Code>
        </p>
        {token.expires_at && (
          <p>
            Expires <Time at={token.expires_at} />.
          </p>
        )}
        <div className="dialog-actions">
          <CopyButton text={token.token} label="Copy token" />
          <Button kind="primary" onClick={onClose}>
            Done
          </Button>
        </div>
      </Dialog>
    );
  }
  return (
    <Dialog title="Enroll a device" onClose={() => !act.busy && onClose()}>
      <form
        onSubmit={(e) => {
          e.preventDefault();
          void act.run(async () => setToken(await post<Token>("/enrollment-tokens", { device_id: id, virtual, ttl_s: Number(ttl), ...(group ? { group } : {}) })));
        }}
      >
        <Field
          label="Device ID"
          hint="3 to 63 lowercase letters, digits or hyphens, such as ubot-004."
          error={id && !valid ? "Use only lowercase letters, digits and hyphens, and start with a letter or digit." : undefined}
        >
          {(ids) => <input {...ids} value={id} onChange={(e) => setId(e.target.value)} required maxLength={63} spellCheck={false} autoCapitalize="none" autoComplete="off" />}
        </Field>
        <Select label="Group" value={group} onChange={setGroup} options={[["", "No group"], ...groups.map((n): [string, string] => [n, n])]} />
        <Select label="Token valid for" value={ttl} onChange={setTtl} options={[["900", "15 minutes"], ["3600", "1 hour"], ["86400", "24 hours"]]} />
        <label className="check">
          <input type="checkbox" checked={virtual} onChange={(e) => setVirtual(e.target.checked)} />
          <span>
            Virtual device
            <span className="hint">Reliability lab faults run only on virtual devices.</span>
          </span>
        </label>
        {act.error !== null && <ErrorNotice error={act.error} title="No token created" />}
        <div className="dialog-actions">
          <Button onClick={onClose} disabled={act.busy}>
            Cancel
          </Button>
          <Button kind="primary" type="submit" busy={act.busy} disabled={!valid}>
            {act.busy ? "Creating token" : "Create token"}
          </Button>
        </div>
      </form>
    </Dialog>
  );
}

function Groups({ devices, groups, onClose }: { devices: Device[]; groups: string[]; onClose: () => void }) {
  const [name, setName] = useState("");
  const [remove, setRemove] = useState<string | null>(null);
  const act = useAction();
  const size = (g: string) => devices.filter((d) => d.group === g).length;
  if (remove !== null) {
    return (
      <ConfirmDialog
        title={`Delete group ${remove}?`}
        action="Delete group"
        busyLabel="Deleting"
        onConfirm={async () => {
          await request("DELETE", `/groups/${encodeURIComponent(remove)}`);
          await Promise.all([refetch("/groups"), refetch("/devices")]);
        }}
        onClose={() => setRemove(null)}
      >
        <p>{plural(size(remove), "device")} in it. The devices themselves stay enrolled.</p>
      </ConfirmDialog>
    );
  }
  return (
    <Dialog title="Groups" onClose={onClose}>
      {groups.length === 0 ? (
        <p className="muted">No groups yet.</p>
      ) : (
        <ul className="group-list">
          {groups.map((g) => (
            <li key={g}>
              <span>{g}</span>
              <span className="muted">{plural(size(g), "device")}</span>
              <Button onClick={() => setRemove(g)}>
                Delete<span className="sr-only"> group {g}</span>
              </Button>
            </li>
          ))}
        </ul>
      )}
      <form
        className="inline-form"
        onSubmit={(e) => {
          e.preventDefault();
          void act.run(async () => {
            await post("/groups", { name: name.trim() });
            setName("");
            await refetch("/groups");
          });
        }}
      >
        <Field label="New group" hint="Lowercase letters, digits and hyphens, up to 32.">
          {(ids) => <input {...ids} value={name} onChange={(e) => setName(e.target.value)} required maxLength={32} pattern="[a-z0-9][a-z0-9\-]*" autoCapitalize="none" />}
        </Field>
        <Button type="submit" busy={act.busy} disabled={!name.trim()}>
          {act.busy ? "Adding" : "Add group"}
        </Button>
      </form>
      {act.error !== null && <ErrorNotice error={act.error} title="Group not added" />}
      <div className="dialog-actions">
        <Button kind="primary" onClick={onClose}>
          Done
        </Button>
      </div>
    </Dialog>
  );
}
