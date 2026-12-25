import { test, expect } from "./mock";

// Pictures for a person to review. They run only when SHOTS names a folder.
const dir = process.env.SHOTS;
const PAGES: [string, string][] = [
  ["overview", "/"],
  ["map", "/map"],
  ["devices", "/devices"],
  ["device", "/devices/ubot-002"],
  ["services", "/services"],
  ["service", "/services/ubot-002/nav-core"],
  ["releases", "/releases"],
  ["release", "/releases/1.2.0"],
  ["compare", "/releases/compare"],
  ["deployments", "/deployments"],
  ["deployment", "/deployments/0f6c2b1e-dep-1"],
  ["deploy-new", "/deployments/new"],
  ["lab", "/lab"],
  ["lab-run", "/lab/exp-1"],
  ["lab-compare", "/lab/compare?runs=exp-1,exp-2,exp-3"],
  ["observability", "/observability"],
  ["audit", "/audit"],
];

for (const theme of ["light", "dark"] as const) {
  for (const [size, viewport] of [["desktop", { width: 1360, height: 860 }], ["phone", { width: 390, height: 844 }]] as const) {
    test(`pictures, ${theme} ${size}`, async ({ page, mock }) => {
      test.skip(!dir, "set SHOTS to a folder to take pictures");
      test.setTimeout(120_000);
      await page.setViewportSize(viewport);
      await page.emulateMedia({ colorScheme: theme });
      for (const [name, path] of PAGES) {
        await page.goto(path);
        await expect(page.getByText("Live updates on")).toBeVisible();
        await expect(page.locator(".loading")).toHaveCount(0);
        await page.screenshot({ path: `${dir}/${name}-${size}-${theme}.png`, fullPage: true });
      }
      await page.goto("/services/ubot-002/nav-core");
      await page.getByRole("button", { name: /^Restart/ }).click();
      await expect(page.getByRole("dialog")).toBeVisible();
      await page.screenshot({ path: `${dir}/dialog-restart-${size}-${theme}.png` });
      await page.goto("/releases");
      await page.getByRole("button", { name: "Upload a release" }).click();
      await expect(page.getByRole("dialog")).toBeVisible();
      await page.screenshot({ path: `${dir}/dialog-upload-${size}-${theme}.png` });
      mock.signedIn = false;
      await page.goto("/");
      await expect(page.getByRole("button", { name: "Sign in" })).toBeVisible();
      await page.screenshot({ path: `${dir}/login-${size}-${theme}.png` });
    });
  }
}
