import { expect, test } from "@playwright/test";

// Pictures of a real deployment for the documentation. They run only when SHOTS names a folder.
const dir = process.env.SHOTS;
const password = process.env.UBOS_ADMIN_PASSWORD ?? "";
type Item = { id: string; kind?: string; version?: string; state?: string };

for (const [size, theme, viewport] of [
  ["desktop", "light", { width: 1360, height: 860 }],
  ["desktop", "dark", { width: 1360, height: 860 }],
  ["phone", "light", { width: 390, height: 844 }],
] as const) {
  test(`pictures of the real fleet, ${theme} ${size}`, async ({ page }) => {
    test.skip(!dir, "set SHOTS to a folder to take pictures");
    test.setTimeout(90_000);
    await page.setViewportSize(viewport);
    await page.emulateMedia({ colorScheme: theme });
    await page.goto("/");
    await page.getByLabel("Username").fill("admin");
    await page.getByLabel("Password").fill(password);
    await page.getByRole("button", { name: "Sign in" }).click();
    await expect(page.getByText("Live updates on")).toBeVisible();
    const items = async (path: string) => ((await (await page.request.get(`/api/v1/${path}?limit=200`)).json()) as { items: Item[] }).items;
    const deployments = await items("deployments");
    const experiments = await items("experiments");
    const failed = deployments.find((d) => d.version === "1.2.0" && d.state === "rolled_back");
    const hang = experiments.find((e) => e.kind === "process_hang");
    expect(failed && hang, "a rolled back deployment and a process_hang run").toBeTruthy();
    for (const [name, path] of [
      ["overview", "/"], ["devices", "/devices"], ["device", "/devices/ubot-002"], ["services", "/services"],
      ["releases", "/releases"], ["release-quarantined", "/releases/1.2.0"], ["deployments", "/deployments"],
      ["deployment-rolled-back", `/deployments/${failed?.id}`], ["lab", "/lab"], ["lab-run", `/lab/${hang?.id}`],
      ["observability", "/observability"], ["audit", "/audit"],
    ] as [string, string][]) {
      await page.goto(path);
      await expect(page.getByText("Live updates on")).toBeVisible();
      await expect(page.locator(".loading")).toHaveCount(0);
      await page.screenshot({ path: `${dir}/${name}-${size}-${theme}.png` });
    }
  });
}
