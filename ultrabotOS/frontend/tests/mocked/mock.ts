import { test as base, expect, type Page, type Route } from "@playwright/test";
import type { Role } from "../../src/api/types";
import * as data from "./data";

export interface Call {
  method: string;
  path: string;
  body: unknown;
  csrf: string | undefined;
}

type Reply = { status?: number; json?: unknown; body?: string; headers?: Record<string, string>; contentType?: string; delay?: number };
type Handler = Reply | ((call: Call, url: URL) => Reply);

export const refuse = (status: number, code: string, message: string): Reply => ({ status, json: { error: { code, message } } });

/** A test-only stand-in for the server, built on route interception. */
export class Mock {
  calls: Call[] = [];
  private handlers = new Map<string, Handler>();
  signedIn = true;
  role: Role = "admin";
  offline = false;

  constructor(readonly page: Page) {
    const list = (f: () => unknown[]) => () => ({ json: { items: f() } });
    const one = <T extends object>(f: () => T[], key: keyof T) => (c: Call) => {
      const hit = f().find((x) => String(x[key]) === decodeURIComponent(c.path.split("/").pop() ?? ""));
      return hit ? { json: hit } : refuse(404, "not_found", "No such item.");
    };
    this.on("GET /auth/me", () => (this.signedIn ? { json: this.session() } : refuse(401, "unauthenticated", "Sign in first.")));
    this.on("POST /auth/login", (c) => {
      const { username, password } = c.body as { username: string; password: string };
      if (password !== "right") return refuse(401, "unauthenticated", "Wrong username or password.");
      this.signedIn = true;
      this.role = username as Role;
      return { json: this.session() };
    });
    this.on("POST /auth/logout", () => {
      this.signedIn = false;
      return { status: 204 };
    });
    this.on("GET /overview", () => ({ json: data.overview() }));
    this.on("GET /devices", list(data.devices));
    this.on("GET /devices/*", one(data.devices, "id"));
    this.on("GET /devices/*/telemetry", () => ({ json: { points: data.telemetry() } }));
    this.on("GET /devices/*/events", (c) => ({ json: { items: data.events().filter((e) => e.device_id === c.path.split("/")[2]) } }));
    this.on("GET /events", list(data.events));
    this.on("GET /commands", list(() => [data.command({ id: "old", state: "succeeded", finished_at: data.ago(3) })]));
    this.on("GET /groups", list(() => [{ name: "surgery" }, { name: "wards" }]));
    this.on("GET /releases", list(data.releases));
    this.on("GET /releases/*", one(data.releases, "version"));
    this.on("GET /deployments", list(data.deployments));
    this.on("GET /deployments/*", one(data.deployments, "id"));
    this.on("GET /experiments", list(data.experiments));
    this.on("GET /experiments/*", one(data.experiments, "id"));
    this.on("GET /experiments/summary", () => ({ json: data.summary() }));
    this.on("GET /metrics/fleet", () => ({ json: data.metrics() }));
    this.on("GET /alerts", list(data.alerts));
    this.on("GET /audit", list(() => data.audit(40)));
    this.on("GET /releases/compare", (_c, url) => ({
      json: {
        a: url.searchParams.get("a"),
        b: url.searchParams.get("b"),
        same_artifact: false,
        size_delta: 20_480,
        services: { added: [], removed: null, changed: [{ name: "nav-core", fields: [{ field: "health", a: { failures: 3, interval_ms: 500 }, b: { failures: 5, interval_ms: 500 } }] }] },
        fields: [{ field: "notes", a: "", b: "Better docking" }],
      },
    }));
  }

  private session() {
    return { username: this.role, role: this.role, csrf_token: "csrf-1" };
  }

  /** Longer and more literal patterns win, whatever the order of registration. */
  on(pattern: string, handler: Handler) {
    this.handlers.set(pattern, handler);
  }

  sent(method: string, path: string): Call[] {
    return this.calls.filter((c) => c.method === method && c.path === path);
  }

  private find(method: string, path: string): Handler | undefined {
    let best: [number, Handler] | undefined;
    for (const [pattern, handler] of this.handlers) {
      const [m, p = ""] = pattern.split(" ");
      const a = p.split("/");
      const b = path.split("/");
      if (m !== method || a.length !== b.length || !a.every((s, i) => s === "*" || s === b[i])) continue;
      const literal = a.filter((s) => s !== "*").length;
      if (!best || literal > best[0]) best = [literal, handler];
    }
    return best?.[1];
  }

  private async handle(route: Route) {
    const req = route.request();
    const url = new URL(req.url());
    if (this.offline) return route.abort("connectionrefused");
    const type = req.headers()["content-type"] ?? "";
    const call: Call = {
      method: req.method(),
      path: url.pathname.replace("/api/v1", ""),
      body: type.includes("application/json") ? req.postDataJSON() : req.postData(),
      csrf: req.headers()["x-csrf-token"],
    };
    this.calls.push(call);
    const h = this.find(call.method, call.path);
    const r = h === undefined ? refuse(404, "not_found", `The mock has no ${call.method} ${call.path}.`) : typeof h === "function" ? h(call, url) : h;
    if (r.delay) await new Promise((done) => setTimeout(done, r.delay));
    await route
      .fulfill({
        status: r.status ?? 200,
        ...(r.headers ? { headers: r.headers } : {}),
        contentType: r.contentType ?? "application/json",
        body: r.body ?? (r.json === undefined ? "" : JSON.stringify(r.json)),
      })
      .catch(() => undefined);
  }

  async install({ fakeStream = true } = {}) {
    await this.page.clock.setFixedTime(data.NOW);
    await this.page.route("**/api/v1/**", (r) => this.handle(r));
    if (!fakeStream) return;
    // A stream the test controls. Real EventSource parsing has its own test.
    await this.page.addInitScript(() => {
      class FakeSource extends EventTarget {
        onopen: (() => void) | null = null;
        onerror: (() => void) | null = null;
        closed = false;
        constructor() {
          super();
          const w = window as unknown as { sources: FakeSource[]; streamDown?: boolean };
          (w.sources ??= []).push(this);
          setTimeout(() => (w.streamDown ? this.onerror?.() : this.onopen?.()), 0);
        }
        close() {
          this.closed = true;
        }
      }
      (window as unknown as { EventSource: unknown }).EventSource = FakeSource;
    });
  }

  async emit(type: string, object: unknown) {
    await this.page.evaluate(
      ([t, d]) => {
        const { sources } = window as unknown as { sources: (EventTarget & { closed: boolean })[] };
        sources.filter((s) => !s.closed).forEach((s) => s.dispatchEvent(new MessageEvent(t as string, { data: JSON.stringify(d) })));
      },
      [type, object],
    );
  }

  async setStream(up: boolean) {
    await this.page.evaluate((on) => {
      const w = window as unknown as { sources: { closed: boolean; onerror: (() => void) | null }[]; streamDown: boolean };
      w.streamDown = !on;
      if (!on) w.sources.filter((s) => !s.closed).forEach((s) => s.onerror?.());
    }, up);
  }
}

export const test = base.extend<{ mock: Mock; problems: string[] }>({
  problems: [
    async ({ page }, use) => {
      const problems: string[] = [];
      page.on("pageerror", (e) => problems.push(String(e)));
      page.on("console", (m) => {
        // The browser logs every refused request; the tests provoke those on purpose.
        if (m.type() === "error" && !m.text().startsWith("Failed to load resource")) problems.push(m.text());
      });
      await use(problems);
      expect(problems, "page errors, console errors and CSP violations").toEqual([]);
    },
    { auto: true },
  ],
  mock: async ({ page }, use) => {
    const mock = new Mock(page);
    await mock.install();
    await use(mock);
  },
});

export { expect };
