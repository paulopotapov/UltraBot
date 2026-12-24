import * as data from "./data";
import { expect, refuse, test } from "./mock";

test("overview states the fleet's condition from the server's counts", async ({ page, mock }) => {
  mock.on("GET /overview", { json: { ...data.overview(), availability_24h_pct: null } });
  await page.goto("/");
  await expect(page.getByText("4 of 5 devices online, 1 failed, 1 degraded. 2 alerts firing.")).toBeVisible();
  await expect(page.locator(".figure")).toHaveText("Unknown");
  await page.getByRole("link", { name: "1 Degraded" }).click();
  await expect(page.getByText("1 of 5 devices")).toBeVisible();
  await expect(page.getByRole("rowheader", { name: /ubot-002/ })).toBeVisible();
});

test("availability is never rounded up to 100%", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/");
  await expect(page.locator(".figure")).toHaveText("99.99%");
});

test("availability says how much of the period was measured", async ({ page, mock }) => {
  await page.goto("/");
  await expect(page.locator(".figure")).toHaveText("99.99%");
  await expect(page.getByText(/Measured for/)).toHaveCount(0);
  mock.on("GET /overview", { json: { ...data.overview(), availability_24h_measured_pct: 12.5 } });
  await page.reload();
  await expect(page.getByText("Measured for 12.50% of the time. The rest was not recorded.")).toBeVisible();
  mock.on("GET /metrics/fleet", { json: { ...data.metrics(), availability_measured_pct: 40 } });
  await page.goto("/observability");
  await expect(page.getByText("Measured for 40.00% of the time")).toBeVisible();
});

test("a processor load that was not measured is unknown, not zero", async ({ page, mock }) => {
  const devices = data.devices().map((d) => (d.id === "ubot-001" ? { ...d, telemetry: { ...d.telemetry, cpu_percent: null } } : d));
  mock.on("GET /devices", { json: { items: devices } });
  await page.goto("/devices");
  await expect(page.getByRole("row", { name: /ubot-001/ }).getByRole("cell", { name: "Unknown" })).toHaveCount(1);
});

test("virtual devices are labelled everywhere, physical ones are not", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  for (const path of ["/", "/devices", "/services", "/deployments/0f6c2b1e-dep-1", "/lab", "/observability", "/deployments/new"]) {
    await page.goto(path);
    await expect(page.locator(".loading")).toHaveCount(0);
    const links = page.locator("main a[href^='/devices/ubot-']");
    await expect(links.first()).toBeVisible();
    for (const link of await links.all()) {
      const id = await link.textContent();
      await expect(link.locator("xpath=following-sibling::*[1][contains(@class,'tag-virtual')]"), `${path} ${id}`).toHaveCount(id === "ubot-005" ? 0 : 1);
    }
  }
});

test("offline devices show unknown, not their old readings", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/devices");
  const row = page.getByRole("row", { name: /ubot-003/ });
  await expect(row).toContainText("Offline");
  await expect(row.getByRole("cell", { name: "Unknown" })).toHaveCount(5);
});

test("simulated readings say so", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/devices/ubot-001");
  await expect(page.getByRole("heading", { name: "Sensor readings Simulated" })).toBeVisible();
  await expect(page.getByRole("row", { name: "UV lamp temperature 31.2 °C Simulated" })).toBeVisible();
});

test("charts draw silence as a gap and never bridge it", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/devices/ubot-001");
  const cpu = page.getByRole("figure").filter({ hasText: "CPU, 100% is one core" });
  await expect(cpu.locator("polyline")).toHaveCount(2);
  await expect(cpu.locator("svg").getByText("No data")).toBeVisible();
  // One missing round trip value splits its line once more.
  await expect(page.getByRole("figure").filter({ hasText: "Round trip to server" }).locator("polyline")).toHaveCount(3);

  await cpu.getByRole("button", { name: /^Table/ }).click();
  // The 5 s grid keeps the newest point and drops the one that just left the 15 minutes.
  await expect(cpu.getByRole("row")).toHaveCount(data.telemetry().length);
  // The silence runs from 14:23:00 to 14:25:00: only its edge is a row, nothing is filled in.
  await expect(cpu.getByRole("row", { name: /^14:2[34]:/ })).toHaveCount(1);
});

test("chart values can be read by keyboard", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/devices/ubot-001");
  const plot = page.getByRole("group", { name: /^Round trip to server/ });
  await plot.focus();
  await page.keyboard.press("End");
  await expect(plot.locator(".tooltip")).toContainText("2.6 ms");
  await page.keyboard.press("Escape");
  await expect(plot.locator(".tooltip")).toBeHidden();
});

test("no telemetry at all is stated, not drawn", async ({ page, mock }) => {
  mock.on("GET /devices/*/telemetry", { json: { points: null } });
  await page.goto("/devices/ubot-001");
  await expect(page.getByText("No data in this period.")).toHaveCount(5);
});

test("sorting is announced and puts unknown values last", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/devices");
  const head = page.getByRole("columnheader", { name: "Round trip" });
  await head.getByRole("button").click();
  await expect(head).toHaveAttribute("aria-sort", "ascending");
  await expect(page.getByRole("rowheader").first()).toContainText("ubot-001");
  await head.getByRole("button").click();
  await expect(head).toHaveAttribute("aria-sort", "descending");
  await expect(page.getByRole("rowheader").first()).toContainText("ubot-005");
  await expect(page.getByRole("rowheader").last()).toContainText("ubot-003");
});

test("filters live in the address", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/devices?status=offline");
  await expect(page.getByText("1 of 5 devices")).toBeVisible();
  await page.getByLabel("Connection").selectOption("");
  await page.getByLabel("Find").fill("theatre");
  await expect(page).toHaveURL("/devices?q=theatre");
  await expect(page.getByRole("rowheader")).toHaveCount(1);
});

test("creates an enrollment token and shows it once", async ({ page, mock }) => {
  mock.on("POST /enrollment-tokens", { status: 201, json: { token: "tok-shown-once", expires_at: "2026-12-23T15:30:00Z" } });
  await page.goto("/devices");
  await page.getByRole("button", { name: "Enroll a device" }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Device ID").fill("Bad ID");
  await expect(dialog.getByRole("button", { name: "Create token" })).toBeDisabled();
  await dialog.getByLabel("Device ID").fill("ubot-009");
  await dialog.getByLabel("Group").selectOption("wards");
  await dialog.getByRole("button", { name: "Create token" }).click();
  await expect(dialog.getByText("tok-shown-once")).toBeVisible();
  expect(mock.sent("POST", "/enrollment-tokens")[0]?.body).toEqual({ device_id: "ubot-009", virtual: true, ttl_s: 3600, group: "wards" });
  await dialog.getByRole("button", { name: "Done" }).click();
  await expect(page.getByText("tok-shown-once")).toHaveCount(0);
});

test("renames a device and keeps the dialog open when refused", async ({ page, mock }) => {
  mock.on("PATCH /devices/*", refuse(422, "invalid_field", "The name is too long."));
  await page.goto("/devices/ubot-001");
  await page.getByRole("button", { name: "Edit name and group" }).click();
  await page.getByLabel("Display name").fill("Ward 4");
  await page.getByRole("button", { name: "Save changes" }).click();
  await expect(page.getByRole("dialog")).toContainText("The name is too long.");

  mock.on("PATCH /devices/*", () => ({ json: data.device(1, { display_name: "Ward 4" }) }));
  await page.getByRole("button", { name: "Save changes" }).click();
  await expect(page.getByRole("dialog")).toHaveCount(0);
  await expect(page.locator(".page-head")).toContainText("Ward 4");
});

test("deletes a group only after naming it", async ({ page, mock }) => {
  mock.on("DELETE /groups/*", { status: 204 });
  await page.goto("/devices");
  await page.getByRole("button", { name: "Manage groups" }).click();
  await page.getByRole("button", { name: "Delete group surgery" }).click();
  await expect(page.getByRole("dialog", { name: "Delete group surgery?" })).toContainText("2 devices in it");
  expect(mock.sent("DELETE", "/groups/surgery")).toHaveLength(0);
  await page.getByRole("button", { name: "Delete group", exact: true }).click();
  await expect.poll(() => mock.sent("DELETE", "/groups/surgery").length).toBe(1);
});

test("a failed load is explained, and a failed refresh keeps the last data", async ({ page, mock }) => {
  mock.on("GET /releases", refuse(500, "internal", "The database is not answering."));
  await page.goto("/releases");
  await expect(page.getByRole("alert")).toContainText("Could not load releases");
  await expect(page.getByRole("alert")).toContainText("The database is not answering.");

  await page.goto("/devices");
  await expect(page.getByRole("rowheader")).toHaveCount(5);
  mock.on("GET /devices", refuse(500, "internal", "The database is not answering."));
  await mock.setStream(false);
  await mock.setStream(true);
  await expect(page.getByText("Could not refresh devices")).toBeVisible();
  await expect(page.getByRole("rowheader")).toHaveCount(5);
});

test("revoked devices are out of the lists until asked for", async ({ page, mock }) => {
  const devices = data.devices().map((d) => (d.id === "ubot-002" ? { ...d, revoked_at: "2026-12-23T10:00:00Z" } : d));
  mock.on("GET /devices", { json: { items: devices } });
  await page.goto("/devices");
  await expect(page.getByRole("link", { name: "ubot-001" })).toBeVisible();
  await expect(page.getByRole("link", { name: "ubot-002" })).toHaveCount(0);
  await page.getByLabel("Connection").selectOption("revoked");
  await expect(page.getByRole("link", { name: "ubot-002" })).toBeVisible();
  await expect(page.getByRole("link", { name: "ubot-001" })).toHaveCount(0);
});
