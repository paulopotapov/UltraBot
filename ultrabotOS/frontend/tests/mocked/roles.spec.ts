import type { Role } from "../../src/api/types";
import { expect, refuse, test } from "./mock";

// [address, control, roles that may use it]
const CONTROLS: [string, string | RegExp, Role[]][] = [
  ["/devices", "Enroll a device", ["admin"]],
  ["/devices", "Manage groups", ["operator", "admin"]],
  ["/devices/ubot-001", "Edit name and group", ["operator", "admin"]],
  ["/devices/ubot-001", /^Restart ubot-001\/nav-core/, ["operator", "admin"]],
  ["/services/ubot-001/nav-core", "Fetch logs", ["operator", "admin"]],
  ["/releases", "Upload a release", ["admin"]],
  ["/releases/1.0.0", "Quarantine", ["admin"]],
  ["/releases/1.0.0", "Verify signature now", ["viewer", "operator", "admin"]],
  ["/deployments/0f6c2b1e-dep-1", "Cancel deployment", ["operator", "admin"]],
  ["/lab", "Review experiment", ["operator", "admin"]],
  ["/audit", "CSV of Audit log", ["operator", "admin"]],
];

for (const role of ["viewer", "operator", "admin"] as const) {
  test(`${role} sees only the controls the role allows`, async ({ page, mock }) => {
    mock.role = role;
    for (const [path, name, allowed] of CONTROLS) {
      await page.goto(path);
      await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
      await expect(page.locator(".loading")).toHaveCount(0);
      await expect(page.getByRole("button", { name }), `${path} ${String(name)}`).toHaveCount(allowed.includes(role) ? 1 : 0);
      if (!allowed.includes(role)) await expect(page.getByText(`Your role is ${role}.`)).toBeVisible();
    }
  });
}

test("a viewer never asks for data the role may not read", async ({ page, mock }) => {
  mock.role = "viewer";
  await page.goto("/audit");
  await expect(page.getByText("An operator or admin can read the audit log and download reports.")).toBeVisible();
  expect(mock.sent("GET", "/audit")).toHaveLength(0);
});

test("shows the server's refusal when the role changed meanwhile", async ({ page, mock }) => {
  mock.on("POST /releases/*/verify", refuse(403, "forbidden", "Your role does not allow this action."));
  await page.goto("/releases/1.0.0");
  await page.getByRole("button", { name: "Verify signature now" }).click();
  await expect(page.getByRole("alert")).toContainText("Your role does not allow this action.");
});
