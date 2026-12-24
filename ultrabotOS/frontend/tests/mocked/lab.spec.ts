import * as data from "./data";
import { expect, test } from "./mock";

test("sets up, confirms and starts an experiment on a virtual device", async ({ page, mock }) => {
  mock.on("POST /experiments", { status: 201, json: data.experiment({ id: "exp-9", kind: "network_delay", device_id: "ubot-001", state: "running" }) });
  await page.goto("/lab");
  await page.getByLabel("Slow the network").check();
  const device = page.getByLabel("Virtual device");
  // ubot-003 is offline and ubot-005 is physical.
  await expect(device.getByRole("option")).toHaveText(["Choose a device", "ubot-001 (virtual)", "ubot-002 (virtual)", "ubot-004 (virtual)"]);
  await device.selectOption("ubot-001");
  await page.getByLabel("Added delay, ms").fill("6000");
  await expect(page.getByText("Enter a whole number from 1 to 5,000.")).toBeVisible();
  await page.getByLabel("Added delay, ms").fill("400");
  await page.getByLabel("Fault lasts, seconds").fill("10");
  await page.getByRole("button", { name: "Review experiment" }).click();
  const dialog = page.getByRole("dialog", { name: "Slow the network on ubot-001?" });
  await expect(dialog.getByText("Virtual")).toBeVisible();
  expect(mock.sent("POST", "/experiments")).toHaveLength(0);
  await dialog.getByRole("button", { name: "Run on ubot-001" }).click();
  await expect(page.getByText(/Experiment started on ubot-001/)).toBeVisible();
  expect(mock.sent("POST", "/experiments")[0]?.body).toEqual({ kind: "network_delay", device_id: "ubot-001", duration_ms: 10_000, magnitude: 400 });
});

test("a server interruption warns that the whole fleet is affected", async ({ page, mock }) => {
  mock.on("POST /experiments", { status: 201, json: data.experiment({ id: "exp-9", kind: "server_interruption", device_id: null, state: "running" }) });
  await page.goto("/lab");
  await page.getByLabel("Interrupt the server").check();
  await expect(page.getByLabel("Virtual device")).toHaveCount(0);
  await page.getByRole("button", { name: "Review experiment" }).click();
  const dialog = page.getByRole("dialog", { name: "Interrupt the fleet server?" });
  await expect(dialog).toContainText("Every device loses its server for 20 s.");
  await dialog.getByRole("button", { name: "Interrupt the server" }).click();
  await expect.poll(() => mock.sent("POST", "/experiments").length).toBe(1);
  expect(mock.sent("POST", "/experiments")[0]?.body).toEqual({ kind: "server_interruption", duration_ms: 20_000 });
});

test("a run shows only the moments that were observed", async ({ page, mock }) => {
  await page.goto("/lab/exp-3");
  await expect(page.locator(".moments").getByText("Not observed")).toHaveCount(3);
  await expect(page.getByText("No event proves the fault and the recovery, so this run failed.")).toBeVisible();

  await page.goto("/lab/exp-1");
  await expect(page.locator(".moments")).toContainText("18 ms to detect");
  await expect(page.locator(".moments")).toContainText("1.24 s to recover");
  await expect(page.locator(".facts > div").filter({ hasText: "Availability between fault and recovery" })).toContainText("98.70%");
  await expect(page.getByRole("table", { name: "Evidence events" }).getByRole("rowheader")).toHaveCount(2);
  expect(mock.sent("GET", "/experiments/exp-1").length).toBeGreaterThan(0);
});

test("a live run fills in as the stream reports it, and can be aborted", async ({ page, mock }) => {
  const live = data.experiment({ id: "exp-1", state: "running", detected_at: null, cleared_at: null, recovered_at: null, detection_ms: null, recovery_ms: null, outcome: "", evidence: [] });
  mock.on("GET /experiments/*", { json: live });
  mock.on("POST /experiments/*/abort", { json: { ...live, state: "aborted" } });
  await page.goto("/lab/exp-1");
  await expect(page.getByText("Not yet observed")).toHaveCount(3);
  await mock.emit("experiment", { ...live, detected_at: data.ago(59), detection_ms: 1000 });
  await expect(page.getByText("Not yet observed")).toHaveCount(2);
  await page.getByRole("button", { name: "Abort" }).click();
  await page.getByRole("dialog", { name: "Abort this experiment on ubot-002?" }).getByRole("button", { name: "Abort experiment" }).click();
  await expect.poll(() => mock.sent("POST", "/experiments/exp-1/abort").length).toBe(1);
});

test("compares runs side by side and points out different faults", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/lab");
  await page.getByRole("checkbox", { name: /exp-1$/ }).check();
  await page.getByRole("checkbox", { name: /exp-2$/ }).check();
  await page.getByRole("link", { name: "Compare 2 runs" }).click();
  await expect(page.getByRole("row", { name: "Recovered in 1.24 s 2.21 s" })).toBeVisible();
  await expect(page.getByText("not like for like")).toBeVisible();
  await expect(page.getByRole("row", { name: "Availability between fault and recovery 98.70% 71.20%" })).toBeVisible();
});

test("the summary counts the runs that no mean can contain", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/lab");
  const fact = (name: string) => page.locator(".facts > div").filter({ hasText: name });
  await expect(fact("Runs in that mean")).toContainText("12");
  await expect(fact("Runs that never recovered")).toContainText("1");
  const row = page.getByRole("table", { name: "Summary by fault" }).getByRole("row", { name: /Disconnect the simulated sensors/ });
  await expect(row.getByRole("cell").last()).toHaveText("1");
});

test("the summary leaves unmeasured figures unknown", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/lab");
  await expect(page.getByRole("table", { name: "Summary by fault" }).getByRole("row", { name: /Disconnect the simulated sensors/ }).getByRole("cell", { name: "Unknown" })).toHaveCount(7);
  await expect(page.locator(".facts > div").filter({ hasText: "Rollbacks that succeeded" })).toContainText("Unknown");
});

test("a number field can be emptied and typed again", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/lab");
  await page.getByLabel("Slow the network").check();
  const lasts = page.getByLabel("Fault lasts, seconds");
  await lasts.press("ControlOrMeta+a");
  await lasts.press("Delete");
  await expect(lasts).toHaveValue("");
  await expect(page.getByRole("button", { name: "Review experiment" })).toBeDisabled();
  await lasts.press("5");
  await expect(lasts).toHaveValue("5");
});
