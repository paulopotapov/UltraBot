import "@fontsource-variable/atkinson-hyperlegible-next/wght.css";
import "@fontsource-variable/atkinson-hyperlegible-mono/wght.css";
import "../src/styles/base.css";
import "../src/styles/ui.css";
import { createRoot } from "react-dom/client";
import { App } from "../src/App";
import { recorded } from "../src/lib/recorded";
import { keepAddress } from "../src/lib/router";
import { startServer } from "./server";

/** The whole dashboard without a server. The page around it can choose the theme: index.html#dark. */
const theme = location.hash.slice(1);
if (theme === "light" || theme === "dark") document.documentElement.dataset.theme = theme;
recorded.notice = "Recorded run with 10 virtual robots";
keepAddress("/map");
await startServer();
createRoot(document.getElementById("root") as HTMLElement).render(<App />);
