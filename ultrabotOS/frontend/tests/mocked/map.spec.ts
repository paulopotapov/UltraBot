import * as data from "./data";
import { expect, test } from "./mock";

// Drawing in software is slow, so the map gets more time than other pages.
test.setTimeout(120_000);

test("the map follows the state that the server reports", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/map");
  await expect(page.locator(".map-canvas")).toBeVisible({ timeout: 60_000 });
  const robots = page.getByRole("region", { name: "Robots" });
  await expect(robots.getByRole("listitem")).toHaveCount(data.devices().length);
  await expect(page.getByText("Positions, the building, the people and the lamps are simulated")).toBeVisible();

  // Failed navigation, and offline: both stand still.
  await robots.getByRole("button", { name: /ubot-004/ }).click();
  await expect(robots.getByRole("heading", { name: "ubot-004" })).toBeVisible();
  await expect(robots.getByRole("definition").filter({ hasText: "Stopped where it was" })).toBeVisible({ timeout: 30_000 });
  await expect(robots.getByRole("listitem").filter({ hasText: "ubot-003" })).toContainText("Stopped where it was");

  // A running robot stops as soon as a message says that its navigation crashed.
  const first = robots.getByRole("listitem").filter({ hasText: "ubot-001" });
  await expect(first).not.toContainText("Stopped");
  const device = data.device(1);
  await mock.emit("device", { ...device, health: "degraded", services: device.services.map((s) => (s.name === "nav-core" ? { ...s, state: "backoff" } : s)) });
  await expect(first).toContainText("Stopped where it was", { timeout: 30_000 });
});

test("camera, pause and choice work without a mouse", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/map");
  await expect(page.locator(".map-canvas")).toBeVisible({ timeout: 60_000 });
  const follow = page.getByRole("button", { name: "Follow" });
  await follow.focus();
  await page.keyboard.press("Enter");
  await expect(follow).toHaveAttribute("aria-pressed", "true");
  await page.getByRole("button", { name: "Pause" }).press("Enter");
  await expect(page.getByRole("button", { name: "Play" })).toBeVisible();
});

test("without 3D the list of robots still works", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.addInitScript(() => {
    HTMLCanvasElement.prototype.getContext = () => null;
  });
  // three.js reports the missing 3D support itself, as an error.
  page.removeAllListeners("console");
  await page.goto("/map");
  await expect(page.getByRole("alert")).toContainText("could not start the 3D view");
  await page.getByRole("button", { name: /ubot-002/ }).click();
  await expect(page.getByRole("heading", { name: "ubot-002" })).toBeVisible();
});
