import { useSyncExternalStore } from "react";

let now = Date.now();
const subs = new Set<() => void>();
let timer: number | undefined;

function subscribe(cb: () => void) {
  subs.add(cb);
  timer ??= window.setInterval(() => {
    now = Date.now();
    subs.forEach((s) => s());
  }, 1000);
  return () => {
    subs.delete(cb);
    if (subs.size === 0) {
      clearInterval(timer);
      timer = undefined;
    }
  };
}

/** The current time, updated each second while something on screen needs it. */
export function useNow(): number {
  return useSyncExternalStore(subscribe, () => now);
}
