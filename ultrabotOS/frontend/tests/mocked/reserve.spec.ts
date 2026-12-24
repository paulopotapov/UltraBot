import * as data from "./data";
import { expect, refuse, test } from "./mock";

const reserved = { reserved_reason: "wheel repair", reserved_by: "operator", reserved_at: data.ago(60) };

test("reserves a device with a reason and ends the reservation", async ({ page, mock }) => {
  mock.on("PATCH /devices/ubot-001", refuse(500, "internal", "The server could not save this."));
  await page.goto("/devices/ubot-001");
  await page.getByRole("button", { name: "Reserve" }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByRole("button", { name: "Reserve" }).click(); // without a reason nothing is sent
  expect(mock.sent("PATCH", "/devices/ubot-001")).toHaveLength(0);
  await dialog.getByLabel("Reason").fill(" wheel repair ");
  await dialog.getByRole("button", { name: "Reserve" }).click();
  await expect(dialog.getByRole("alert")).toContainText("could not save");

  mock.on("PATCH /devices/ubot-001", { json: data.device(1, reserved) });
  mock.on("GET /devices/ubot-001", { json: data.device(1, reserved) });
  await dialog.getByRole("button", { name: "Reserve" }).click();
  await expect(dialog).toHaveCount(0);
  expect(mock.sent("PATCH", "/devices/ubot-001").at(-1)?.body).toEqual({ reserved_reason: "wheel repair" });
  await expect(page.getByText("wheel repair. Reserved by operator")).toBeVisible();

  mock.on("PATCH /devices/ubot-001", { json: data.device(1, { reserved_reason: "", reserved_by: "", reserved_at: null }) });
  mock.on("GET /devices/ubot-001", { json: data.device(1) });
  await page.getByRole("button", { name: "End reservation" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "End reservation" }).click();
  await expect(page.getByRole("button", { name: "Reserve", exact: true })).toBeVisible();
  expect(mock.sent("PATCH", "/devices/ubot-001").at(-1)?.body).toEqual({ reserved_reason: "" });
});

test("a new deployment leaves reserved devices out and names them", async ({ page, mock }) => {
  mock.on("GET /devices", { json: { items: [data.device(1), data.device(2, reserved), data.device(3)] } });
  await page.goto("/deployments/new");
  await expect(page.getByText("The whole fleet, 2 devices")).toBeVisible();
  await expect(page.getByText("1 reserved device left out: ubot-002 (wheel repair).")).toBeVisible();
  await expect(page.getByLabel("Include ubot-002")).toHaveCount(0);
  await page.goto("/devices");
  await expect(page.getByRole("row", { name: /ubot-002/ }).getByText("Reserved")).toBeVisible();
});
