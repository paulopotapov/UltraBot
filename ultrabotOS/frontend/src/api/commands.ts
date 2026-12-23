import { useSyncExternalStore } from "react";
import { post } from "./client";
import { seed, useQuery } from "./store";
import type { Command, CommandState } from "./types";

const TERMINAL: CommandState[] = ["succeeded", "failed", "rejected", "expired"];
export const isDone = (c: Command | undefined) => c !== undefined && TERMINAL.includes(c.state);

/** The last command sent from this browser for each slot, e.g. "ubot-001/nav-core". */
const last = new Map<string, string>();
const subs = new Set<() => void>();

export function clearCommands() {
  last.clear();
}

export async function sendCommand(slot: string, path: string, body?: unknown): Promise<Command> {
  const { command } = await post<{ command: Command }>(path, body);
  seed(`/commands/${command.id}`, command);
  last.set(slot, command.id);
  subs.forEach((s) => s());
  return command;
}

function subscribe(cb: () => void) {
  subs.add(cb);
  return () => subs.delete(cb);
}

/** Follows a command to its end. Polls as well, so a lost stream cannot leave it hanging. */
export function useCommand(id: string | null | undefined): Command | undefined {
  const path = id ? `/commands/${id}` : null;
  const live = useQuery<Command>(path, 0).data;
  useQuery<Command>(path && !isDone(live) ? path : null, 2000);
  return live;
}

export function useLastCommand(slot: string): Command | undefined {
  return useCommand(useSyncExternalStore(subscribe, () => last.get(slot)));
}
