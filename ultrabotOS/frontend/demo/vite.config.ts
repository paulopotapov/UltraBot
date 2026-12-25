import { resolve } from "node:path";
import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";

// Relative addresses, so that the result works from any folder of a web server.
export default defineConfig({
  root: import.meta.dirname,
  base: "./",
  publicDir: "../public",
  plugins: [react()],
  build: {
    outDir: "../dist-demo",
    emptyOutDir: true,
    assetsInlineLimit: 0,
    target: "es2022",
    rolldownOptions: { input: ["index.html", "draw.html"].map((f) => resolve(import.meta.dirname, f)) },
  },
});
