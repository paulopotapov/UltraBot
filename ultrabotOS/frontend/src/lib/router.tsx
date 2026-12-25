import { useSyncExternalStore, type AnchorHTMLAttributes, type MouseEvent } from "react";

/** Where the dashboard is: the address of the page, or, inside another page, an address of its own. */
let own: URL | null = null;
const here = () => own ?? location;

/** For a demonstration inside another page, whose address belongs to that page. */
export function keepAddress(start: string) {
  own = new URL(start, "http://demonstration");
}

const subs = new Set<() => void>();
const notify = () => subs.forEach((s) => s());
window.addEventListener("popstate", notify);

function subscribe(cb: () => void) {
  subs.add(cb);
  return () => subs.delete(cb);
}

export function navigate(to: string, replace = false) {
  if (to === here().pathname + here().search) return;
  const pathChanged = new URL(to, here().href).pathname !== here().pathname;
  if (own) own = new URL(to, own);
  else history[replace ? "replaceState" : "pushState"](null, "", to);
  if (pathChanged) window.scrollTo(0, 0);
  notify();
}

export function usePath(): string {
  return useSyncExternalStore(subscribe, () => here().pathname);
}

export function useSearch(): URLSearchParams {
  return new URLSearchParams(useSyncExternalStore(subscribe, () => here().search));
}

/** A filter kept in the address, so views can be shared and survive a reload. */
export function useParam(name: string, fallback = ""): [string, (v: string) => void] {
  const value = useSearch().get(name) ?? fallback;
  const set = (v: string) => {
    const q = new URLSearchParams(here().search);
    if (v === fallback) q.delete(name);
    else q.set(name, v);
    const s = q.toString();
    navigate(here().pathname + (s ? `?${s}` : ""), true);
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
    <a {...rest} href={own ? `#${to}` : to} onClick={click}>
      {children}
    </a>
  );
}
