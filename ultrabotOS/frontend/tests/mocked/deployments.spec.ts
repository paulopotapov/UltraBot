import type { TargetState } from "../../src/api/types";
import * as data from "./data";
import { expect, refuse, test } from "./mock";

test("creates a canary deployment after a review that names every target", async ({ page, mock }) => {
  mock.on("POST /deployments", { status: 201, json: data.deployment() });
  await page.goto("/deployments/new");
  const review = page.getByRole("button", { name: "Review deployment" });
  await expect(review).toBeDisabled();
  await expect(page.getByLabel("Version", { exact: true }).getByRole("option", { name: /1\.2\.0/ })).toHaveCount(0);
  await page.getByLabel("Version", { exact: true }).selectOption("1.1.0");
  for (const id of ["ubot-001", "ubot-002", "ubot-003", "ubot-004"]) await page.getByLabel(`Include ${id}`).check();
  await expect(page.getByText("1 chosen device already on 1.1.0: ubot-004.")).toBeVisible();
  await expect(page.getByText("ubot-003 not connected.")).toBeVisible();
  await expect(page.getByText("1.1.0 to 4 devices in 3 waves: 1, then 2, then 1.")).toBeVisible();

  await page.getByLabel("Healthy within, seconds").fill("0");
  await expect(page.getByText("Enter a whole number from 1 to 600.")).toBeVisible();
  await expect(review).toBeDisabled();
  await page.getByLabel("Healthy within, seconds").fill("20");
  await review.click();

  const dialog = page.getByRole("dialog", { name: "Deploy 1.1.0 to 4 devices?" });
  await expect(dialog.getByRole("listitem")).toHaveCount(4);
  await expect(dialog.getByText("Virtual")).toHaveCount(4);
  await dialog.getByRole("button", { name: "Start deployment" }).click();
  await expect(page).toHaveURL(/\/deployments\/0f6c2b1e-dep-1$/);
  expect(mock.sent("POST", "/deployments")[0]?.body).toEqual({
    version: "1.1.0",
    strategy: "canary",
    device_ids: ["ubot-001", "ubot-002", "ubot-003", "ubot-004"],
    canary_count: 1,
    concurrency: 2,
    max_failures: 0,
    health_timeout_ms: 20_000,
    soak_ms: 5000,
    max_retries: 0,
  });
});

test("schedules a rolling deployment for a group", async ({ page, mock }) => {
  mock.on("POST /deployments", { status: 201, json: data.deployment({ state: "scheduled" }) });
  await page.goto("/deployments/new?version=1.1.0");
  await page.getByLabel("One group").check();
  await page.getByLabel("Group", { exact: true }).selectOption("surgery");
  await page.getByLabel(/^Rolling/).check();
  await expect(page.getByLabel("Canary devices")).toHaveCount(0);
  await page.getByLabel("At a set time").check();
  await page.getByLabel("Start time").fill("2026-12-23T10:00");
  await expect(page.getByText("Choose a time in the future.")).toBeVisible();
  await page.getByLabel("Start time").fill("2026-12-24T03:00");
  await page.getByRole("button", { name: "Review deployment" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "Schedule deployment" }).click();
  await expect.poll(() => mock.sent("POST", "/deployments").length).toBe(1);
  expect(mock.sent("POST", "/deployments")[0]?.body).toMatchObject({ group: "surgery", strategy: "rolling", scheduled_at: "2026-12-24T03:00:00.000Z" });
});

test("warns about a release built to fail", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/deployments/new?version=1.9.0");
  await expect(page.getByText("This release was built to fail in the reliability lab.")).toBeVisible();
});

test("follows each device through the stream", async ({ page, mock }) => {
  await page.goto("/deployments/0f6c2b1e-dep-1");
  const row = page.getByRole("row", { name: /ubot-001/ });
  await expect(row).toContainText("896 KiB of 1.7 MiB");
  await expect(row.getByRole("listitem").filter({ hasText: "Download" })).toContainText("in progress");
  await expect(row.getByRole("listitem").filter({ hasText: "Install" })).toContainText("not reached");

  const step = async (state: TargetState, message = "") => {
    const d = data.deployment();
    await mock.emit("deployment", { ...d, targets: d.targets.map((t) => (t.device_id === "ubot-001" ? { ...t, state, message } : t)) });
  };
  await step("switching");
  await expect(row).toContainText("Switching version");
  await step("rejected", "checksum mismatch");
  await expect(row).toContainText("Rejected");
  await expect(row).toContainText("checksum mismatch");
  // The final state does not say where the check failed, so the page does not either.
  await expect(row.getByRole("listitem").filter({ hasText: "Verify" })).toContainText("not recorded");
  await expect(row.getByRole("listitem").filter({ hasText: "Install" })).toContainText("not reached");
});

test("pause acts at once, rollback asks and names devices and versions", async ({ page, mock }) => {
  mock.on("POST /deployments/*/pause", () => {
    mock.on("GET /deployments/*", { json: data.deployment({ state: "paused" }) });
    return { json: data.deployment({ state: "paused" }), delay: 300 };
  });
  await page.goto("/deployments/0f6c2b1e-dep-1");
  await page.getByRole("button", { name: "Pause" }).click();
  await expect(page.getByRole("button", { name: "Pause" })).toBeDisabled();
  await expect(page.getByRole("button", { name: "Resume" })).toBeVisible();

  mock.on("POST /deployments/*/rollback", refuse(409, "conflict", "The rollout has just finished."));
  await page.getByRole("button", { name: "Roll back" }).click();
  const dialog = page.getByRole("dialog", { name: "Roll back the deployment of 1.1.0?" });
  await expect(dialog.getByRole("listitem")).toHaveText(/ubot-004\s+Virtual\s*to 1\.0\.0/);
  await dialog.getByRole("button", { name: "Roll back" }).click();
  await expect(dialog.getByRole("alert")).toContainText("The rollout has just finished.");
});

test("offers only the actions that fit the state", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/deployments/7a11d0c4-dep-0");
  await expect(page.locator(".page-head").getByRole("button")).toHaveText(["Retry"]);
  await expect(page.getByRole("alert")).toContainText("1 device failed, 0 allowed");
  await page.getByRole("button", { name: "Retry" }).click();
  await expect(page.getByRole("dialog").getByRole("listitem")).toHaveCount(2);
});

test("offers a retry when a succeeded deployment left devices behind", async ({ page, mock }) => {
  const target = { wave: 0, from_version: "1.0.0", attempts: 1, message: "", started_at: data.ago(50), finished_at: data.ago(40) };
  const done = (state: "skipped" | "failed", message: string) =>
    data.deployment({ state: "succeeded", targets: [{ ...target, device_id: "ubot-001", state: "succeeded" }, { ...target, device_id: "ubot-002", state, message }] });
  mock.on("GET /deployments/*", { json: done("skipped", "the device was offline") });
  await page.goto("/deployments/any");
  await page.getByRole("button", { name: "Retry" }).click();
  await expect(page.getByRole("dialog").getByRole("listitem")).toHaveText([/^ubot-002/]);
  mock.on("GET /deployments/*", { json: done("skipped", "already runs this version") });
  await page.reload();
  await expect(page.getByRole("button", { name: "Roll back" })).toBeVisible();
  await expect(page.getByRole("button", { name: "Retry" })).toHaveCount(0);
});
