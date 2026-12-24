import * as data from "./data";
import { expect, refuse, test } from "./mock";

test("filters the log and loads older entries from where it ended", async ({ page, mock }) => {
  let after: string | null = null;
  mock.on("GET /audit", (_c, url) => {
    after = url.searchParams.get("before_id") ?? after;
    return { json: { items: url.searchParams.has("before") ? data.audit(30, 200) : data.audit(200) } };
  });
  await page.goto("/audit");
  await expect(page.getByText("Latest 200 entries")).toBeVisible();
  await page.getByRole("button", { name: "Load older entries" }).click();
  await expect(page.getByText("Latest 230 entries")).toBeVisible();
  expect(after).toBe("199");
  await expect(page.getByRole("button", { name: "Load older entries" })).toHaveCount(0);
  await page.getByLabel("Outcome").selectOption("denied");
  await expect(page.getByText(/^32 of the latest 230 entries$/)).toBeVisible();
  await expect(page).toHaveURL(/outcome=denied/);
});

test("downloads a report under the server's file name, and reports a failure", async ({ page, mock }) => {
  mock.on("GET /reports/security", { body: "at,actor\n", contentType: "text/csv", headers: { "Content-Disposition": 'attachment; filename="security-2026.csv"' } });
  await page.goto("/audit");
  const waiting = page.waitForEvent("download");
  await page.getByRole("button", { name: "CSV of Security" }).click();
  expect((await waiting).suggestedFilename()).toBe("security-2026.csv");
  await expect(page.getByText("Downloaded security-2026.csv.")).toBeVisible();

  mock.on("GET /reports/deployments", { body: "at\n", contentType: "text/csv", headers: { "X-Report-Truncated": "true" } });
  await page.getByRole("button", { name: "CSV of Deployments" }).click();
  await expect(page.getByText("the oldest rows are missing")).toBeVisible();

  mock.on("GET /reports/audit", refuse(500, "internal", "The report could not be written."));
  await page.getByRole("button", { name: "JSON of Audit log" }).click();
  await expect(page.getByRole("alert")).toContainText("The report could not be written.");
});
