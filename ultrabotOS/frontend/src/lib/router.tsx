import { useSyncExternalStore, type AnchorHTMLAttributes, type MouseEvent } from "react";

const subs = new Set<() => void>();
const notify = () => subs.forEach((s) => s());
window.addEventListener("popstate", notify);

function subscribe(cb: () => void) {
  subs.add(cb);
  return () => subs.delete(cb);
}

export function navigate(to: string, replace = false) {
  if (to === location.pathname + location.search) return;
  const pathChanged = new URL(to, location.href).pathname !== location.pathname;
  history[replace ? "replaceState" : "pushState"](null, "", to);
  if (pathChanged) window.scrollTo(0, 0);
  notify();
}

export function usePath(): string {
  return useSyncExternalStore(subscribe, () => location.pathname);
}

export function useSearch(): URLSearchParams {
  return new URLSearchParams(useSyncExternalStore(subscribe, () => location.search));
}

/** A filter kept in the address, so views can be shared and survive a reload. */
export function useParam(name: string, fallback = ""): [string, (v: string) => void] {
  const value = useSearch().get(name) ?? fallback;
  const set = (v: string) => {
    const q = new URLSearchParams(location.search);
    if (v === fallback) q.delete(name);
    else q.set(name, v);
    const s = q.toString();
    navigate(location.pathname + (s ? `?${s}` : ""), true);
  };
  return [value, set];
}

export function match(pattern: string, path: string): Record<string, string> | null {
  const a = pattern.split("/").filter(Boolean);
  const b = path.split("/").filter(Boolean);
  if (a.length !== b.length) return null;
  const params: Record<string, string> = {};
  for (let i = 0; i < a.length; i++) {
    const p = a[i] ?? "";
    const v = b[i] ?? "";
    if (p.startsWith(":")) {
      try {
        params[p.slice(1)] = decodeURIComponent(v);
      } catch {
        return null;
      }
    } else if (p !== v) return null;
  }
  return params;
}

export function Link({ to, onClick, children, ...rest }: { to: string } & AnchorHTMLAttributes<HTMLAnchorElement>) {
  const click = (e: MouseEvent<HTMLAnchorElement>) => {
    onClick?.(e);
    if (e.defaultPrevented || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
    e.preventDefault();
    navigate(to);
  };
  return (
    <a {...rest} href={to} onClick={click}>
      {children}
    </a>
  );
}
