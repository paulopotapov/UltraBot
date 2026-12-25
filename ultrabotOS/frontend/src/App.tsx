import { Component, useCallback, useEffect, useRef, useState, type ReactNode } from "react";
import { ApiError, logout, me, messageOf, setSessionHandler, setUnauthorizedHandler } from "./api/client";
import { clearStore, useQuery } from "./api/store";
import { startStream, stopStream, useStream } from "./api/stream";
import type { Session } from "./api/types";
import { clearCommands } from "./api/commands";
import { clock } from "./lib/format";
import { Link, match, usePath } from "./lib/router";
import { SessionContext, useSession } from "./lib/session";
import { recorded } from "./lib/recorded";
import { useTheme, type Theme } from "./lib/theme";
import { Button, ErrorNotice, Notice, useAction } from "./ui/bits";
import { Audit } from "./pages/Audit";
import { DeploymentPage, Deployments } from "./pages/Deployments";
import { NewDeployment } from "./pages/NewDeployment";
import { DevicePage } from "./pages/Device";
import { Devices } from "./pages/Devices";
import { ComparePage, ExperimentPage, Lab } from "./pages/Lab";
import { Login } from "./pages/Login";
import { MapPage } from "./pages/Map";
import { Observability } from "./pages/Observability";
import { Overview } from "./pages/Overview";
import { ReleaseCompare, ReleasePage, Releases } from "./pages/Releases";
import { ServicePage, Services } from "./pages/Services";

interface Route {
  pattern: string;
  title: string;
  view: (p: Record<string, string>) => ReactNode;
}

const ROUTES: Route[] = [
  { pattern: "/", title: "Fleet overview", view: () => <Overview /> },
  { pattern: "/map", title: "Live map", view: () => <MapPage /> },
  { pattern: "/devices", title: "Devices", view: () => <Devices /> },
  { pattern: "/devices/:id", title: "Device", view: (p) => <DevicePage key={p.id} id={p.id ?? ""} /> },
  { pattern: "/services", title: "Services", view: () => <Services /> },
  { pattern: "/services/:device/:name", title: "Service", view: (p) => <ServicePage key={`${p.device}/${p.name}`} deviceId={p.device ?? ""} name={p.name ?? ""} /> },
  { pattern: "/releases", title: "Releases", view: () => <Releases /> },
  { pattern: "/releases/compare", title: "Compare releases", view: () => <ReleaseCompare /> },
  { pattern: "/releases/:version", title: "Release", view: (p) => <ReleasePage key={p.version} version={p.version ?? ""} /> },
  { pattern: "/deployments", title: "Deployments", view: () => <Deployments /> },
  { pattern: "/deployments/new", title: "New deployment", view: () => <NewDeployment /> },
  { pattern: "/deployments/:id", title: "Deployment", view: (p) => <DeploymentPage key={p.id} id={p.id ?? ""} /> },
  { pattern: "/lab", title: "Reliability lab", view: () => <Lab /> },
  { pattern: "/lab/compare", title: "Compare runs", view: () => <ComparePage /> },
  { pattern: "/lab/:id", title: "Experiment", view: (p) => <ExperimentPage key={p.id} id={p.id ?? ""} /> },
  { pattern: "/observability", title: "Observability", view: () => <Observability /> },
  { pattern: "/audit", title: "Audit and reports", view: () => <Audit /> },
];

const NAV: [string, string][] = [
  ["/", "Fleet overview"],
  ["/map", "Live map"],
  ["/devices", "Devices"],
  ["/services", "Services"],
  ["/releases", "Releases"],
  ["/deployments", "Deployments"],
  ["/lab", "Reliability lab"],
  ["/observability", "Observability"],
  ["/audit", "Audit and reports"],
];

type Auth = { kind: "checking" } | { kind: "out"; reason?: string } | { kind: "error"; error: unknown } | { kind: "in"; session: Session };

export function App() {
  const [auth, setAuth] = useState<Auth>({ kind: "checking" });

  const check = useCallback(() => {
    me().then(
      (session) => setAuth({ kind: "in", session }),
      (error: unknown) => setAuth(error instanceof ApiError && error.status === 401 ? { kind: "out" } : { kind: "error", error }),
    );
  }, []);

  const signOut = useCallback((reason?: string) => {
    stopStream();
    clearStore();
    clearCommands();
    setAuth(reason ? { kind: "out", reason } : { kind: "out" });
  }, []);

  useEffect(() => {
    setUnauthorizedHandler(() => signOut("Your session has ended. Sign in again to continue."));
    check();
  }, [check, signOut]);

  useEffect(() => {
    setSessionHandler((session) => {
      if (auth.kind !== "in" || (auth.session.username === session.username && auth.session.role === session.role)) return;
      clearStore();
      clearCommands();
      setAuth({ kind: "in", session });
    });
    const look = () => {
      if (document.visibilityState !== "visible") return;
      me().catch((error: unknown) => {
        if (error instanceof ApiError && error.status === 401) signOut("Your session has ended. Sign in again to continue.");
      });
    };
    if (auth.kind !== "in") return;
    document.addEventListener("visibilitychange", look);
    return () => document.removeEventListener("visibilitychange", look);
  }, [auth, signOut]);

  const signedIn = auth.kind === "in";
  useEffect(() => {
    if (!signedIn) return;
    startStream();
    return stopStream;
  }, [signedIn]);

  if (auth.kind === "checking") {
    return (
      <p className="splash" role="status">
        Contacting the ultrabotOS server
      </p>
    );
  }
  if (auth.kind === "error") {
    return (
      <main className="splash">
        <h1>ultrabotOS</h1>
        <Notice tone="bad" title="The ultrabotOS server did not answer">
          {messageOf(auth.error)}
        </Notice>
        <Button
          kind="primary"
          onClick={() => {
            setAuth({ kind: "checking" });
            check();
          }}
        >
          Try again
        </Button>
      </main>
    );
  }
  if (auth.kind === "out") return <Login reason={auth.reason} onSignedIn={(session) => setAuth({ kind: "in", session })} />;
  return (
    <SessionContext value={auth.session}>
      {/* A new user starts with a fresh page: a form or a question of the last one is not theirs. */}
      <Shell key={`${auth.session.username} ${auth.session.role}`} onSignedOut={() => signOut()} />
    </SessionContext>
  );
}

function Shell({ onSignedOut }: { onSignedOut: () => void }) {
  const path = usePath();
  const [menu, setMenu] = useState(false);
  const first = useRef(true);
  // Kept loaded on every page, because every mention of a device shows whether it is virtual.
  useQuery("/devices");

  let current: { route: Route; params: Record<string, string> } | undefined;
  for (const route of ROUTES) {
    const params = match(route.pattern, path);
    if (params) {
      current = { route, params };
      break;
    }
  }
  const title = current?.route.title ?? "Page not found";
  const name = current?.params.id ?? current?.params.version ?? current?.params.name;

  useEffect(() => {
    document.title = `${name ? `${name}, ` : ""}${title} | ultrabotOS`;
    if (first.current) {
      first.current = false;
      return;
    }
    // Moves screen reader and keyboard users to the new page.
    document.querySelector<HTMLElement>("main h1")?.focus({ preventScroll: true });
  }, [path, title, name]);

  return (
    <div className="shell">
      <a className="skip" href="#main">
        Skip to content
      </a>
      <div className={menu ? "rail rail-open" : "rail"}>
        <div className="brand">
          <Link to="/" onClick={() => setMenu(false)}>
            <img src={`${import.meta.env.BASE_URL}icon.svg`} alt="" width="26" height="26" />
            ultrabotOS
          </Link>
          <Button kind="quiet" className="menu-button" aria-expanded={menu} aria-controls="rail-body" onClick={() => setMenu(!menu)}>
            Menu
          </Button>
        </div>
        <div id="rail-body" className="rail-body">
          <nav aria-label="Main">
            <ul>
              {NAV.map(([to, label]) => {
                const on = to === "/" ? path === "/" : path === to || path.startsWith(to + "/");
                return (
                  <li key={to}>
                    <Link to={to} aria-current={on ? (path === to ? "page" : "true") : undefined} onClick={() => setMenu(false)}>
                      {label}
                    </Link>
                  </li>
                );
              })}
            </ul>
          </nav>
          <Account onSignedOut={onSignedOut} />
        </div>
      </div>
      <div className="stage">
        <StreamBar />
        <main id="main" tabIndex={-1}>
          <Boundary key={path}>
            {current ? (
              current.route.view(current.params)
            ) : (
              <>
                <h1 tabIndex={-1}>Page not found</h1>
                <p>
                  Nothing lives at this address. <Link to="/">Go to the fleet overview</Link>
                </p>
              </>
            )}
          </Boundary>
        </main>
      </div>
    </div>
  );
}

function Account({ onSignedOut }: { onSignedOut: () => void }) {
  const session = useSession();
  const [theme, setTheme] = useTheme();
  const act = useAction();
  return (
    <div className="account">
      <label className="theme">
        Theme
        <select value={theme} onChange={(e) => setTheme(e.target.value as Theme)}>
          <option value="system">Match system</option>
          <option value="light">Light</option>
          <option value="dark">Dark</option>
        </select>
      </label>
      <p>
        <strong>{session.username}</strong>
        <span>Role: {session.role}</span>
      </p>
      <Button
        busy={act.busy}
        onClick={() => {
          void act.run(logout).then((ok) => ok && onSignedOut());
        }}
      >
        {act.busy ? "Signing out" : "Sign out"}
      </Button>
      {act.error !== null && <ErrorNotice error={act.error} title="Still signed in" />}
    </div>
  );
}

function StreamBar() {
  const s = useStream();
  return (
    <div className={`stream stream-${s.status}`} role="status">
      {s.status === "live" && (recorded.notice || "Live updates on")}
      {s.status === "connecting" && "Connecting to live updates"}
      {s.status === "lost" && (
        <>
          <strong>Live updates lost at {clock(s.since)}.</strong> Values on this page may be out of date. Reconnecting.
        </>
      )}
    </div>
  );
}

class Boundary extends Component<{ children: ReactNode }, { error: unknown }> {
  override state = { error: null as unknown };
  static getDerivedStateFromError(error: unknown) {
    return { error };
  }
  override render() {
    if (this.state.error === null) return this.props.children;
    return (
      <>
        <h1 tabIndex={-1}>This page stopped working</h1>
        <ErrorNotice error={this.state.error} title="The dashboard could not draw this page" />
        <Button onClick={() => this.setState({ error: null })}>Draw it again</Button>
      </>
    );
  }
}
