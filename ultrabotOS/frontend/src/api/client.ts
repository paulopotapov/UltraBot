import type { Session } from "./types";

const BASE = "/api/v1";
const CSRF_KEY = "ubos-csrf";

export class ApiError extends Error {
  constructor(
    readonly status: number,
    readonly code: string,
    message: string,
  ) {
    super(message);
    this.name = "ApiError";
  }
}

let csrf: string | null = readCsrf();
let onUnauthorized: () => void = () => undefined;
let onSession: (session: Session) => void = () => undefined;

function readCsrf(): string | null {
  try {
    return sessionStorage.getItem(CSRF_KEY);
  } catch {
    return null;
  }
}

function rememberCsrf(token: string | null) {
  csrf = token;
  try {
    if (token) sessionStorage.setItem(CSRF_KEY, token);
    else sessionStorage.removeItem(CSRF_KEY);
  } catch {
    /* storage blocked: the token lives in memory until reload */
  }
}

/** Hears who is signed in whenever the server says so. All tabs share one cookie, so another tab can change it. */
export function setSessionHandler(handler: (session: Session) => void) {
  onSession = handler;
}

export function setUnauthorizedHandler(handler: () => void) {
  onUnauthorized = handler;
}

const FALLBACK: Record<number, string> = {
  400: "The server rejected the request as invalid.",
  401: "Your session has ended. Sign in again.",
  403: "Your role does not allow this.",
  404: "The server has no such item.",
  409: "The current state does not allow this.",
  413: "The upload is larger than the server accepts.",
  429: "Too many attempts. Wait a moment, then try again.",
  502: "The server is not reachable through its proxy.",
  503: "The server is not ready.",
};

export function errorFrom(status: number, body: string): ApiError {
  try {
    const parsed = JSON.parse(body) as { error?: { code?: string; message?: string } };
    if (parsed.error?.message) return new ApiError(status, parsed.error.code ?? "error", parsed.error.message);
  } catch {
    /* not JSON: use the fallback text */
  }
  return new ApiError(status, `http_${status}`, FALLBACK[status] ?? `The server answered with status ${status}.`);
}

async function send(method: string, path: string, init: RequestInit): Promise<Response> {
  const headers = new Headers(init.headers);
  headers.set("Accept", "application/json");
  if (method !== "GET" && csrf) headers.set("X-CSRF-Token", csrf);
  let res: Response;
  try {
    res = await fetch(BASE + path, { ...init, method, headers, credentials: "same-origin", cache: "no-store" });
  } catch {
    throw new ApiError(0, "network", "No connection to the server.");
  }
  if (!res.ok) {
    const err = errorFrom(res.status, await res.text().catch(() => ""));
    if (res.status === 401 && !path.startsWith("/auth/")) onUnauthorized();
    if (err.code === "csrf") void me().catch(() => undefined); // the token of a session that another tab has replaced
    throw err;
  }
  return res;
}

export async function request<T>(method: string, path: string, body?: unknown): Promise<T> {
  const init: RequestInit =
    body === undefined ? {} : { body: JSON.stringify(body), headers: { "Content-Type": "application/json" } };
  const res = await send(method, path, init);
  const text = await res.text();
  if (!text) return undefined as T;
  try {
    return JSON.parse(text) as T;
  } catch {
    throw new ApiError(res.status, "bad_response", "The server sent a reply this dashboard cannot read.");
  }
}

export const get = <T>(path: string) => request<T>("GET", path);
export const post = <T>(path: string, body: unknown = {}) => request<T>("POST", path, body);

export async function login(username: string, password: string): Promise<Session> {
  const s = await post<Session>("/auth/login", { username, password });
  rememberCsrf(s.csrf_token ?? null);
  return s;
}

export async function me(): Promise<Session> {
  const s = await get<Session>("/auth/me");
  if (s.csrf_token) rememberCsrf(s.csrf_token);
  onSession(s);
  return s;
}

export async function logout(): Promise<void> {
  await post("/auth/logout");
  rememberCsrf(null);
}

/** XMLHttpRequest because fetch cannot report how much of an upload has been sent. */
export function upload<T>(path: string, form: FormData, onProgress: (sent: number, total: number) => void): Promise<T> {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    xhr.open("POST", BASE + path);
    xhr.setRequestHeader("Accept", "application/json");
    if (csrf) xhr.setRequestHeader("X-CSRF-Token", csrf);
    xhr.upload.onprogress = (e) => {
      if (e.lengthComputable) onProgress(e.loaded, e.total);
    };
    xhr.onerror = () => reject(new ApiError(0, "network", "The connection dropped during the upload."));
    xhr.onload = () => {
      if (xhr.status >= 200 && xhr.status < 300) {
        try {
          resolve((xhr.responseText ? JSON.parse(xhr.responseText) : undefined) as T);
        } catch {
          reject(new ApiError(xhr.status, "bad_response", "The server sent a reply this dashboard cannot read."));
        }
        return;
      }
      const err = errorFrom(xhr.status, xhr.responseText);
      if (xhr.status === 401) onUnauthorized();
      if (err.code === "csrf") void me().catch(() => undefined);
      reject(err);
    };
    xhr.send(form);
  });
}

export async function download(path: string, fallbackName: string): Promise<{ name: string; truncated: boolean }> {
  const res = await send("GET", path, {});
  const blob = await res.blob();
  const name = /filename="?([^";]+)"?/.exec(res.headers.get("Content-Disposition") ?? "")?.[1] ?? fallbackName;
  const url = URL.createObjectURL(blob);
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 10_000);
  return { name, truncated: res.headers.has("X-Report-Truncated") };
}

export function messageOf(err: unknown): string {
  return err instanceof Error ? err.message : "Something unexpected happened in the dashboard.";
}
