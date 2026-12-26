import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";

const target = process.env.UBOS_URL ?? "https://localhost:8443";

export default defineConfig({
  plugins: [react()],
  // Inlined assets become data: URLs, which the strict CSP (default-src 'self') blocks.
  build: { assetsInlineLimit: 0, sourcemap: false, target: "es2022", chunkSizeWarningLimit: 800 },
  // At least as strict as the server's policy, so tests against the build fail on anything it would block.
  preview: {
    port: 4173,
    strictPort: true,
    headers: { "Content-Security-Policy": [
        "default-src 'none'",
        ...["script", "style", "img", "font", "connect", "manifest"].map((k) => `${k}-src 'self'`),
        "base-uri 'none'; form-action 'self'; frame-ancestors 'none'; object-src 'none'",
      ].join("; ") },
  },
  server: { proxy: { "/api": { target, secure: false, changeOrigin: true } } },
});
