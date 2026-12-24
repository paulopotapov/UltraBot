import * as data from "./data";
import { expect, refuse, test } from "./mock";

test("restart asks first, then follows the command's own state", async ({ page, mock }) => {
  mock.on("POST /devices/*/services/*/restart", { status: 202, json: { command: data.command() } });
  mock.on("GET /commands/*", { json: data.command() });
  await page.goto("/services?device=ubot-001&service=nav-core");
  await page.getByRole("button", { name: "Restart ubot-001/nav-core" }).click();
  const dialog = page.getByRole("dialog", { name: "Restart nav-core on ubot-001?" });
  await expect(dialog.getByText("Virtual")).toBeVisible();
  expect(mock.sent("POST", "/devices/ubot-001/services/nav-core/restart")).toHaveLength(0);
  await dialog.getByRole("button", { name: "Restart nav-core" }).click();
  await expect(dialog).toHaveCount(0);
  expect(mock.sent("POST", "/devices/ubot-001/services/nav-core/restart")[0]?.csrf).toBe("csrf-1");

  const row = page.getByRole("row", { name: /nav-core/ });
  await expect(row).toContainText("Restart queued on the server");
  await expect(row.getByRole("button", { name: /^Stop/ })).toBeDisabled();
  await mock.emit("command", data.command({ state: "sent", sent_at: data.ago(4) }));
  await expect(row).toContainText("Restart sent to the device");
  await mock.emit("command", data.command({ state: "accepted" }));
  await expect(row).toContainText("Restart accepted by the device");
  await mock.emit("command", data.command({ state: "succeeded", finished_at: data.ago(3.5) }));
  await expect(row).toContainText("Restart succeeded in 1.50 s");
  await expect(row.getByRole("button", { name: /^Stop/ })).toBeEnabled();
});

test("reports a rejected command with the device's reason", async ({ page, mock }) => {
  mock.on("POST /devices/*/services/*/stop", { status: 202, json: { command: data.command({ params: { op: "stop", service: "nav-core" } }) } });
  mock.on("GET /commands/*", { json: data.command({ state: "rejected", message: "A deployment is running", finished_at: data.ago(4) }) });
  await page.goto("/services/ubot-001/nav-core");
  await page.getByRole("button", { name: /^Stop/ }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Stop nav-core" }).click();
  // No stream message arrives here: polling alone has to find the result.
  await expect(page.getByText("A deployment is running")).toBeVisible();
  await expect(page.getByText(/Stop rejected/)).toBeVisible();
});

test("a refused request stays in the dialog, and Escape leaves everything alone", async ({ page, mock }) => {
  mock.on("POST /devices/*/services/*/restart", refuse(409, "conflict", "A deployment is changing this device."));
  await page.goto("/services/ubot-001/nav-core");
  const open = page.getByRole("button", { name: /^Restart/ });
  await open.click();
  await page.getByRole("dialog").getByRole("button", { name: "Restart nav-core" }).click();
  await expect(page.getByRole("dialog")).toContainText("A deployment is changing this device.");
  await page.keyboard.press("Escape");
  await expect(page.getByRole("dialog")).toHaveCount(0);
  await expect(open).toBeFocused();
});

test("a stopped service offers start only", async ({ page, mock }) => {
  mock.on("POST /devices/*/services/*/start", { status: 202, json: { command: data.command({ params: { op: "start", service: "motion-mock" } }) } });
  mock.on("GET /commands/*", { json: data.command() });
  await page.goto("/services/ubot-004/motion-mock");
  await expect(page.getByRole("button", { name: /^Restart/ })).toHaveCount(0);
  await page.getByRole("button", { name: /^Start/ }).click();
  await expect(page.getByText("Start queued on the server")).toBeVisible();
});

test("fetches logs and shows them as plain text", async ({ page, mock }) => {
  const done = data.command({ id: "log-1", kind: "get_logs", state: "succeeded", finished_at: data.ago(4), log_lines: ["pose ok", "<b>not markup</b>"] });
  mock.on("POST /devices/*/services/*/logs", { status: 202, json: { command: { ...done, state: "pending", log_lines: null, finished_at: null } } });
  mock.on("GET /commands/*", { json: done });
  await page.goto("/services/ubot-001/nav-core");
  await page.getByLabel("Lines, up to 500").fill("501");
  await expect(page.getByRole("button", { name: "Fetch logs" })).toBeDisabled();
  await page.getByLabel("Lines, up to 500").fill("50");
  await page.getByRole("button", { name: "Fetch logs" }).click();
  await expect(page.getByRole("group", { name: "Log lines of nav-core" })).toHaveText("pose ok\n<b>not markup</b>");
  expect(mock.sent("POST", "/devices/ubot-001/services/nav-core/logs")[0]?.body).toEqual({ max_lines: 50 });
});

test("shows recovery rules and recovery events", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/services/ubot-002/nav-core");
  await expect(page.getByText("Yes, its failure rolls back a deployment")).toBeVisible();
  await expect(page.getByText("5 within 1 min")).toBeVisible();
  await expect(page.getByRole("row", { name: /Service recovered/ })).toContainText("Down 1.24 s");
});

test("a live update that removes the row leaves the open question alone", async ({ page, mock }) => {
  mock.on("POST /devices/*/services/*/stop", { status: 202, json: { command: data.command({ params: { op: "stop", service: "nav-core" } }) } });
  mock.on("GET /commands/*", { json: data.command() });
  await page.goto("/services?device=ubot-001&state=healthy");
  await page.getByRole("button", { name: "Stop ubot-001/nav-core" }).click();
  const dialog = page.getByRole("dialog", { name: "Stop nav-core on ubot-001?" });
  await expect(dialog).toBeVisible();
  const device = data.devices().find((d) => d.id === "ubot-001");
  await mock.emit("device", { ...device, services: device?.services?.map((s) => ({ ...s, state: "unhealthy" })) });
  await expect(page.getByRole("button", { name: "Stop ubot-001/nav-core" })).toHaveCount(0);
  await expect(dialog).toBeVisible();
  await dialog.getByRole("button", { name: "Stop nav-core" }).click();
  await expect(dialog).toHaveCount(0);
  expect(mock.sent("POST", "/devices/ubot-001/services/nav-core/stop")).toHaveLength(1);
});
