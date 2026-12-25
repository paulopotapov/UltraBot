import AxeBuilder from "@axe-core/playwright";
import { expect, test } from "./mock";

const PAGES = [
  "/", "/map", "/devices", "/devices/ubot-002", "/services", "/services/ubot-002/nav-core", "/releases", "/releases/1.2.0", "/releases/compare",
  "/deployments", "/deployments/0f6c2b1e-dep-1", "/deployments/7a11d0c4-dep-0", "/deployments/new?version=1.9.0", "/lab", "/lab/exp-1", "/lab/compare?runs=exp-1,exp-2",
  "/observability?device=ubot-001", "/audit",
];
const TAGS = ["wcag2a", "wcag2aa", "wcag21a", "wcag21aa", "wcag22aa"];

for (const scheme of ["light", "dark"] as const) {
  for (const [size, viewport] of [["desktop", { width: 1360, height: 860 }], ["phone", { width: 375, height: 812 }]] as const) {
    test(`no axe violations, ${scheme} ${size}`, async ({ page, mock }) => {
      test.setTimeout(120_000);
      await page.emulateMedia({ colorScheme: scheme });
      await page.setViewportSize(viewport);
      const check = async (where: string) => {
        const { violations } = await new AxeBuilder({ page }).withTags(TAGS).analyze();
        expect.soft(violations.map((v) => `${v.id}: ${v.nodes.map((n) => n.target.join(" ")).slice(0, 4).join(" | ")}`), where).toEqual([]);
        const wide = await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
        expect.soft(wide, `${where} scrolls sideways`).toBeLessThanOrEqual(0);
      };
      for (const path of PAGES) {
        await page.goto(path);
        await expect(page.locator(".loading")).toHaveCount(0);
        await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
        await check(path);
      }
      await page.goto("/services/ubot-001/nav-core");
      await page.getByRole("button", { name: /^Stop/ }).click();
      await check("confirmation dialog");
      mock.signedIn = false;
      await page.goto("/");
      await expect(page.getByRole("button", { name: "Sign in" })).toBeVisible();
      await check("sign-in");
    });
  }
}

test("the main navigation and a destructive dialog work by keyboard alone", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/");
  await expect(page.getByRole("heading", { level: 1 })).toBeVisible();
  await page.keyboard.press("Tab");
  await expect(page.getByRole("link", { name: "Skip to content" })).toBeFocused();
  await page.getByRole("link", { name: "Releases" }).focus();
  await page.keyboard.press("Enter");
  await expect(page.getByRole("heading", { level: 1, name: "Releases" })).toBeFocused();
  await expect(page).toHaveTitle("Releases | ultrabotOS");

  await page.goto("/releases/1.0.0");
  await page.getByRole("button", { name: "Quarantine" }).focus();
  await page.keyboard.press("Enter");
  const dialog = page.getByRole("dialog");
  await expect(dialog).toBeVisible();
  for (let i = 0; i < 6; i++) {
    await page.keyboard.press("Tab");
    expect(await page.evaluate(() => document.activeElement === document.body || !!document.activeElement?.closest("dialog"))).toBe(true);
  }
  await page.keyboard.press("Escape");
  await expect(page.getByRole("button", { name: "Quarantine" })).toBeFocused();
});

test("the phone menu opens, closes on navigation and reports its state", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.setViewportSize({ width: 375, height: 812 });
  await page.goto("/");
  const menu = page.getByRole("button", { name: "Menu" });
  await expect(menu).toHaveAttribute("aria-expanded", "false");
  await expect(page.getByRole("link", { name: "Audit and reports" })).toBeHidden();
  await menu.click();
  await page.getByRole("link", { name: "Audit and reports" }).click();
  await expect(menu).toHaveAttribute("aria-expanded", "false");
  await expect(page.getByRole("heading", { level: 1, name: "Audit and reports" })).toBeVisible();
});
