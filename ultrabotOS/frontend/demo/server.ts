import address from "./recording.json?url";

/**
 * A stand-in for the server, inside the browser. It answers with what a real server said during a run with ten
 * virtual robots, with every time moved to today, and refuses everything that would change something.
 */
export async function startServer() {
  const { at, answers } = (await (await fetch(address)).json()) as { at: number; answers: Record<string, unknown> };
  const texts = new Map(Object.entries(answers).map(([path, answer]) => [path, JSON.stringify(answer)]));
  const today = (text: string) => {
    const later = Date.now() - at;
    return text.replace(/"(\d{4}-\d\d-\d\dT[\d:.]+Z)"/g, (all, time: string) => (Number.isNaN(Date.parse(time)) ? all : `"${new Date(Date.parse(time) + later).toISOString()}"`));
  };
  const answer = (status: number, body: string) => new Response(body, { status, headers: { "Content-Type": "application/json" } });
  const refuse = (status: number, code: string, message: string) => answer(status, JSON.stringify({ error: { code, message } }));

  const real = window.fetch.bind(window);
  window.fetch = async (input, init) => {
    const url = new URL(input instanceof Request ? input.url : input, location.href);
    const [, path] = /\/api\/v1(\/.*)$/.exec(url.pathname) ?? [];
    if (path === undefined) return real(input, init);
    if (path === "/auth/me") return answer(200, JSON.stringify({ username: "demo", role: "admin" }));
    if ((init?.method ?? "GET") !== "GET") return refuse(409, "recording", "This is a recording, so nothing can be changed here.");
    const device = url.searchParams.get("device");
    const text = (device ? texts.get(`${path}?device=${device}`) : undefined) ?? (device && path === "/events" ? texts.get(`/devices/${device}/events`) : undefined) ?? texts.get(path);
    return text === undefined ? refuse(404, "not_found", "This is not in the recording.") : answer(200, today(text));
  };

  /** It opens and stays silent. */
  window.EventSource = class extends EventTarget {
    onopen: (() => void) | null = null;
    constructor() {
      super();
      setTimeout(() => this.onopen?.(), 0);
    }
    close() {
      this.onopen = null;
    }
  } as unknown as typeof EventSource;
}
