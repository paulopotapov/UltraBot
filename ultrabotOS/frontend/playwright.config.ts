import { defineConfig, devices } from "@playwright/test";

const live = process.env.UBOS_URL;

export default defineConfig({
  testDir: "tests",
  outputDir: "test-results",
  fullyParallel: true,
  workers: 2,
  forbidOnly: !!process.env.CI,
  reporter: [["list"]],
  use: { ...devices["Desktop Chrome"], locale: "en-GB", timezoneId: "Europe/Lisbon", screenshot: "only-on-failure" },
  projects: [
    { name: "mocked", testDir: "tests/mocked", use: { baseURL: "http://localhost:4173" } },
    {
      name: "live",
      testDir: "tests/live",
      // One fleet: tests change its state, so they run in order.
      fullyParallel: false,
      workers: 1,
      timeout: 240_000,
      use: { baseURL: live, ignoreHTTPSErrors: true },
    },
  ],
  ...(live ? {} : { webServer: { command: "npx vite preview", url: "http://localhost:4173", reuseExistingServer: false } }),
});
