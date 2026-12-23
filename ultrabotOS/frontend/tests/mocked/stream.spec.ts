import * as data from "./data";
import { expect, Mock, test } from "./mock";

test("applies device changes from the stream without a reload", async ({ page, mock }) => {
  await page.goto("/devices");
  const row = page.getByRole("row", { name: /ubot-001/ });
  await expect(row).toContainText("Healthy");
  await mock.emit("device", data.device(1, { health: "failed", rtt_ms: 88 }));
  await expect(row).toContainText("Failed");
  await expect(row).toContainText("88 ms");
});

test("says when live updates are lost, then reloads everything on return", async ({ page, mock }) => {
  await page.goto("/devices");
  await expect(page.getByText("Live updates on")).toBeVisible();
  await mock.setStream(false);
  await expect(page.getByText(/Live updates lost at \d\d:\d\d:\d\d/)).toBeVisible();

  // This change happens while nobody is listening.
  mock.on("GET /devices", { json: { items: [data.device(1, { status: "offline", health: "unknown" })] } });
  const before = mock.sent("GET", "/devices").length;
  await mock.setStream(true);
  await expect(page.getByText("Live updates on")).toBeVisible();
  await expect(page.getByRole("row", { name: /ubot-001/ })).toContainText("Offline");
  expect(mock.sent("GET", "/devices").length).toBeGreaterThan(before);
});

test("an ended session on the stream leads to sign-in", async ({ page, mock }) => {
  await page.goto("/devices");
  await expect(page.getByText("Live updates on")).toBeVisible();
  mock.signedIn = false;
  mock.on("GET /devices", { status: 401, json: { error: { code: "unauthenticated", message: "Sign in first." } } });
  await mock.setStream(false);
  await expect(page.getByRole("button", { name: "Sign in" })).toBeVisible();
});

test("reads the wire format through the browser's own EventSource", async ({ page }) => {
  const mock = new Mock(page);
  await mock.install({ fakeStream: false });
  const body = `: keep-alive\n\nevent: device\ndata: ${JSON.stringify(data.device(1, { health: "failed" }))}\n\n`;
  mock.on("GET /stream", { contentType: "text/event-stream", body, delay: 500 });
  await page.goto("/devices");
  await expect(page.getByRole("row", { name: /ubot-001/ })).toContainText("Failed");
  // The mocked stream ends after one message, so the dashboard has to reconnect by itself.
  await expect.poll(() => mock.sent("GET", "/stream").length, { timeout: 10_000 }).toBeGreaterThan(1);
});
