import { expect, refuse, test } from "./mock";

test("signs in, keeps the CSRF token for writes, and signs out", async ({ page, mock }) => {
  mock.signedIn = false;
  await page.goto("/devices");
  await page.getByLabel("Username").fill("operator");
  await page.getByLabel("Password").fill("wrong");
  await page.getByRole("button", { name: "Sign in" }).click();
  await expect(page.getByRole("alert")).toContainText("Wrong username or password.");

  await page.getByLabel("Password").fill("right");
  await page.getByLabel("Password").press("Enter");
  await expect(page.getByRole("heading", { level: 1, name: "Devices" })).toBeVisible();

  await page.getByRole("button", { name: "Sign out" }).click();
  await expect(page.getByRole("button", { name: "Sign in" })).toBeVisible();
  expect(mock.sent("POST", "/auth/logout")[0]?.csrf).toBe("csrf-1");
  await expect(page.getByText("ubot-001")).toHaveCount(0);
});

test("shows the rate limit message", async ({ page, mock }) => {
  mock.signedIn = false;
  mock.on("POST /auth/login", refuse(429, "rate_limited", "Too many failed sign-ins. Try again in 40 s."));
  await page.goto("/");
  await page.getByLabel("Username").fill("admin");
  await page.getByLabel("Password").fill("x");
  await page.getByRole("button", { name: "Sign in" }).click();
  await expect(page.getByRole("alert")).toContainText("Try again in 40 s.");
});

test("returns to sign-in when the session ends", async ({ page, mock }) => {
  await page.goto("/");
  await expect(page.getByRole("heading", { level: 1, name: "Fleet overview" })).toBeVisible();
  mock.on("GET /releases", refuse(401, "unauthenticated", "Sign in first."));
  await page.getByRole("link", { name: "Releases" }).click();
  await expect(page.getByText("Your session has ended. Sign in again to continue.")).toBeVisible();
});

test("says so when the server cannot be reached, and recovers", async ({ page, mock }) => {
  mock.offline = true;
  await page.goto("/");
  await expect(page.getByRole("alert")).toContainText("No connection to the server.");
  mock.offline = false;
  await page.getByRole("button", { name: "Try again" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "Fleet overview" })).toBeVisible();
});

test("keeps the chosen theme after a reload", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.emulateMedia({ colorScheme: "light" });
  await page.goto("/");
  const colour = () => page.evaluate(() => getComputedStyle(document.body).backgroundColor);
  const light = await colour();
  await page.getByLabel("Theme").selectOption("dark");
  const dark = await colour();
  expect(dark).not.toBe(light);
  await page.reload();
  await expect(page.getByLabel("Theme")).toHaveValue("dark");
  expect(await colour()).toBe(dark);
});

test("an unknown address offers a way back", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/nothing/here");
  await expect(page.getByRole("heading", { level: 1, name: "Page not found" })).toBeVisible();
  await page.getByRole("link", { name: "Go to the fleet overview" }).click();
  await expect(page).toHaveURL("/");
});

test("follows a sign-in that another tab made", async ({ page, mock }) => {
  await page.goto("/services/ubot-001/nav-core");
  await page.getByRole("button", { name: /^Restart/ }).click();
  await expect(page.getByRole("dialog")).toBeVisible();
  mock.role = "viewer";
  await page.evaluate(() => document.dispatchEvent(new Event("visibilitychange")));
  await expect(page.getByText("Role: viewer")).toBeVisible();
  await expect(page.getByRole("dialog")).toHaveCount(0);
  await expect(page.getByRole("button", { name: /^Restart/ })).toHaveCount(0);

  mock.signedIn = false;
  await page.evaluate(() => document.dispatchEvent(new Event("visibilitychange")));
  await expect(page.getByText("Your session has ended. Sign in again to continue.")).toBeVisible();
});

test("asks who is signed in when its CSRF token is refused", async ({ page, mock }) => {
  mock.on("POST /devices/*/services/*/restart", refuse(403, "csrf", "the X-CSRF-Token header is missing or wrong"));
  await page.goto("/services/ubot-001/nav-core");
  await page.getByRole("button", { name: /^Restart/ }).click();
  mock.role = "operator";
  await page.getByRole("dialog").getByRole("button", { name: "Restart nav-core" }).click();
  await expect(page.getByText("Role: operator")).toBeVisible();
});
