import { expect, test, type Page } from "@playwright/test";

/*
 * Runs against a real deployment: UBOS_URL and UBOS_ADMIN_PASSWORD must be set.
 * The tests change one virtual device and put its version back afterwards.
 * UBOS_DEVICE picks that device.
 */
const password = process.env.UBOS_ADMIN_PASSWORD;
const DEVICE = process.env.UBOS_DEVICE ?? "ubot-001";
const GOOD = ["1.0.0", "1.1.0"];

test.describe.configure({ mode: "serial" });

async function signIn(page: Page) {
  await page.goto("/");
  await page.getByLabel("Username").fill("admin");
  await page.getByLabel("Password").fill(password ?? "");
  await page.getByRole("button", { name: "Sign in" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "Fleet overview" })).toBeVisible();
  await expect(page.getByText("Live updates on")).toBeVisible();
}

const fact = (page: Page, name: string) => page.locator(".facts > div").filter({ has: page.getByText(name, { exact: true }) }).locator("dd");

let problems: string[] = [];

test.beforeEach(async ({ page }) => {
  if (!process.env.UBOS_URL || !password) throw new Error("Set UBOS_URL and UBOS_ADMIN_PASSWORD to run the live suite.");
  problems = [];
  page.on("pageerror", (e) => problems.push(e.message));
  page.on("console", (m) => {
    if (/Content.Security.Policy/i.test(m.text())) problems.push(m.text());
  });
  await signIn(page);
});

test.afterEach(() => {
  expect(problems, "page errors and blocked content").toEqual([]);
});

test("every area loads from the real server", async ({ page }) => {
  for (const [link, heading] of [
    ["Devices", "Devices"],
    ["Services", "Services"],
    ["Releases", "Releases"],
    ["Deployments", "Deployments"],
    ["Reliability lab", "Reliability lab"],
    ["Observability", "Observability"],
    ["Audit and reports", "Audit and reports"],
  ] as const) {
    await page.getByRole("navigation").getByRole("link", { name: link, exact: true }).click();
    await expect(page.getByRole("heading", { level: 1, name: heading, exact: true })).toBeVisible();
    await expect(page.locator(".loading")).toHaveCount(0);
    await expect(page.getByRole("alert").filter({ hasText: "Could not load" })).toHaveCount(0);
  }
});

test("the device is online, labelled virtual, and its telemetry keeps moving", async ({ page }) => {
  await page.goto("/devices");
  const row = page.getByRole("row", { name: new RegExp(DEVICE) });
  await expect(row).toContainText("Virtual");
  await expect(row).toContainText("Online");
  await page.goto(`/devices/${DEVICE}`);
  await expect(page.getByRole("heading", { name: "Sensor readings Simulated" })).toBeVisible();
  const cpu = page.getByRole("figure").filter({ hasText: "CPU, 100% is one core" });
  await expect(cpu.locator("polyline").first()).toBeVisible();
  const latest = cpu.locator("figcaption");
  const before = await latest.innerText();
  await expect.poll(() => latest.innerText(), { timeout: 30_000 }).not.toBe(before);
});

test("restarts a service, follows the command and fetches its log", async ({ page }) => {
  await page.goto(`/services?device=${DEVICE}&service=nav-core`);
  const row = page.getByRole("row", { name: /nav-core/ });
  await expect(row).toContainText("Healthy");
  await row.getByRole("button", { name: /^Restart/ }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Restart nav-core" }).click();
  await expect(row).toContainText("Restart succeeded", { timeout: 60_000 });
  await expect(row).toContainText("Healthy", { timeout: 60_000 });

  await page.goto(`/services/${DEVICE}/nav-core`);
  await page.getByLabel("Lines, up to 500").fill("50");
  await page.getByRole("button", { name: "Fetch logs" }).click();
  await expect(page.getByText(/Log request succeeded/)).toBeVisible({ timeout: 60_000 });
  await expect(page.getByRole("group", { name: "Log lines of nav-core" })).toHaveText(/\S/);
});

test("verifies the signature of a stored release and compares two", async ({ page }) => {
  await page.goto("/releases/1.1.0");
  await page.getByRole("button", { name: /^Verify/ }).click();
  await expect(page.getByText("The stored files are intact")).toBeVisible({ timeout: 30_000 });
  await page.goto("/releases/compare?a=1.0.0&b=1.1.0");
  await expect(page.getByRole("heading", { name: "Changed values" })).toBeVisible();
});

test("deploys another version to one device and rolls it back", async ({ page }) => {
  await page.goto(`/devices/${DEVICE}`);
  const version = fact(page, "Current version");
  await expect(version).toHaveText(/^\d+\.\d+\.\d+/);
  const from = (await version.innerText()).match(/^\d+\.\d+\.\d+/)?.[0] ?? "";
  const to = GOOD.find((v) => v !== from) ?? "1.1.0";

  await page.goto(`/deployments/new?version=${to}`);
  await page.getByLabel(`Include ${DEVICE}`).check();
  await page.getByRole("button", { name: "Review deployment" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Start deployment" }).click();
  await expect(page.getByRole("heading", { level: 1, name: `Deployment of ${to}` })).toBeVisible();
  const head = page.locator(".page-head");
  await expect(head).toContainText("Succeeded", { timeout: 150_000 });
  await expect(page.getByRole("row", { name: new RegExp(DEVICE) })).toContainText("Succeeded");

  await page.getByRole("button", { name: "Roll back" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Roll back" }).click();
  await expect(head).toContainText("Rolled back", { timeout: 150_000 });
  await page.goto(`/devices/${DEVICE}`);
  await expect(version).toContainText(from, { timeout: 30_000 });
});

test("kills a process in the lab and sees it recover", async ({ page }) => {
  await page.goto("/lab");
  await page.getByLabel("Kill a process").check();
  await page.getByLabel("Virtual device").selectOption(DEVICE);
  await page.getByLabel("Service", { exact: true }).selectOption("nav-core");
  await page.getByRole("button", { name: "Review experiment" }).click();
  await page.getByRole("dialog").getByRole("button", { name: `Run on ${DEVICE}` }).click();
  await expect(page.getByText(`Experiment started on ${DEVICE}`)).toBeVisible();
  // Rows are newest first, so the first one is this run.
  const run = page.getByRole("table", { name: "Experiment runs" }).getByRole("row").nth(1);
  await expect(run).toContainText("Kill a process");
  await run.getByRole("link", { name: "Kill a process" }).click();
  await expect(page.locator(".page-head")).toContainText("Passed", { timeout: 150_000 });
  await expect(page.locator(".moments")).toContainText("to recover");
  await expect(page.getByRole("table", { name: "Evidence events" }).getByRole("row")).not.toHaveCount(0);
});

test("the audit log names the work above and a report downloads", async ({ page }) => {
  await page.goto("/audit");
  await expect(page.getByRole("row", { name: /experiment.create/i }).first()).toBeVisible();
  const waiting = page.waitForEvent("download");
  await page.getByRole("button", { name: "CSV of Audit log" }).click();
  expect((await waiting).suggestedFilename()).toMatch(/^ultrabotos-audit-.*\.csv$/);
});

test("signing out ends the session on the server", async ({ page }) => {
  await page.getByRole("button", { name: "Sign out" }).click();
  await expect(page.getByRole("button", { name: "Sign in" })).toBeVisible();
  expect((await page.request.get("/api/v1/auth/me")).status()).toBe(401);
});
