import "@fontsource-variable/atkinson-hyperlegible-next/wght.css";
import "../src/styles/base.css";
import "../src/styles/ui.css";
import "./demo.css";
import { useEffect, useMemo, useState } from "react";
import { createRoot } from "react-dom/client";
import { INVENTED } from "../src/map/floors";
import { LiveMap } from "../src/map/LiveMap";
import type { Unit } from "../src/map/simulation";
import { State } from "../src/ui/Status";

/** The map of the dashboard without a server: sample robots, one of which stops from time to time. */
const IDS = Array.from({ length: 3 }, (_, i) => `ubot-${String(i + 1).padStart(3, "0")}`);
const EVERY = 45_000;
const FOR = 9_000;

const fleet = (stopped: string): Unit[] => IDS.map((id) => ({ id, running: id !== stopped, tone: id === stopped ? "warn" : "good" }));

function Demo() {
  const [stopped, setStopped] = useState("");
  const units = useMemo(() => fleet(stopped), [stopped]);
  useEffect(() => {
    let n = 0;
    const timer = setInterval(() => setStopped(IDS[(n += 1) % IDS.length] ?? ""), EVERY);
    return () => clearInterval(timer);
  }, []);
  useEffect(() => {
    if (!stopped) return;
    const timer = setTimeout(() => setStopped(""), FOR);
    return () => clearTimeout(timer);
  }, [stopped]);
  return (
    <main>
      <h1 className="sr-only">UltraBot live map</h1>
      <LiveMap
        units={units}
        note={`Demonstration. The robots' movement and their faults are simulated in this browser, and the floor plan is ${INVENTED ? "invented" : "drawn by hand"}.`}
        details={(id) => (
          <>
            <dl>
              <div>
                <dt>Navigation</dt>
                <dd>
                  <State value={id === stopped ? "backoff" : "healthy"} />
                </dd>
              </div>
            </dl>
            <button type="button" className="demo-fault" disabled={stopped !== ""} onClick={() => setStopped(id)}>
              {stopped === id ? "Restarting navigation" : "Crash its navigation"}
            </button>
          </>
        )}
      />
    </main>
  );
}

createRoot(document.getElementById("root") as HTMLElement).render(<Demo />);
