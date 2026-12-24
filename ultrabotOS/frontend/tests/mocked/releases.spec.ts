import * as data from "./data";
import { expect, refuse, test } from "./mock";

const file = (name: string, text: string) => ({ name, mimeType: "application/octet-stream", buffer: Buffer.from(text) });

test("uploads the three signed files and explains a refusal", async ({ page, mock }) => {
  mock.on("POST /releases", refuse(422, "signature_invalid", "The Ed25519 signature does not verify."));
  await page.goto("/releases");
  await page.getByRole("button", { name: "Upload a release" }).click();
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Manifest").setInputFiles(file("manifest.json", "not json"));
  await expect(dialog).toContainText("This file is not JSON");
  await dialog.getByLabel("Manifest").setInputFiles(file("manifest.json", JSON.stringify(data.manifest("1.3.0"))));
  await expect(dialog).toContainText("ultrabot-stack 1.3.0 with 3 services");
  await dialog.getByLabel("Signature").setInputFiles(file("manifest.sig", "c2ln"));
  await expect(dialog.getByRole("button", { name: "Upload release" })).toBeDisabled();
  await dialog.getByLabel("Artifact").setInputFiles(file("artifact.tar.gz", "tiny"));
  await expect(dialog).toContainText("The size differs from the one in the manifest");
  await dialog.getByRole("button", { name: "Upload release" }).click();
  await expect(dialog.getByRole("alert")).toContainText("The signature does not match the manifest");
  await expect(dialog.getByRole("alert")).toContainText("The Ed25519 signature does not verify.");

  mock.on("POST /releases", { status: 201, json: data.release("1.3.0") });
  mock.on("GET /releases/1.3.0", { json: data.release("1.3.0") });
  await dialog.getByRole("button", { name: "Upload release" }).click();
  await expect(page.getByRole("heading", { level: 1, name: "Release 1.3.0" })).toBeVisible();
  const sent = mock.sent("POST", "/releases").at(-1);
  expect(sent?.csrf).toBe("csrf-1");
});

test("verifies stored bytes and shows a failure as a failure", async ({ page, mock }) => {
  const result = { version: "1.0.0", signature_valid: true, checksum_valid: false, manifest_valid: true, key_id: "3f9a1c0b7de25a41", verified_at: data.ago(0), message: "" };
  mock.on("POST /releases/*/verify", { json: result });
  await page.goto("/releases/1.0.0");
  await page.getByRole("button", { name: "Verify signature now" }).click();
  await expect(page.getByRole("alert")).toContainText("The stored files failed verification");
  await expect(page.getByRole("alert")).toContainText("checksum does not match");
  mock.on("POST /releases/*/verify", { json: { ...result, checksum_valid: true } });
  await page.getByRole("button", { name: "Verify signature now" }).click();
  await expect(page.getByText("The stored files are intact")).toBeVisible();
});

test("quarantine needs a reason and names the release", async ({ page, mock }) => {
  mock.on("POST /releases/*/quarantine", { json: data.release("1.0.0", { status: "quarantined" }) });
  await page.goto("/releases/1.0.0");
  await page.getByRole("button", { name: "Quarantine" }).click();
  const dialog = page.getByRole("dialog", { name: "Quarantine release 1.0.0?" });
  await dialog.getByRole("button", { name: "Quarantine 1.0.0" }).click();
  await expect(dialog.getByRole("alert")).toContainText("Enter a reason first.");
  expect(mock.sent("POST", "/releases/1.0.0/quarantine")).toHaveLength(0);
  await dialog.getByLabel("Reason").fill("Docking regressions");
  await dialog.getByRole("button", { name: "Quarantine 1.0.0" }).click();
  await expect(dialog).toHaveCount(0);
  expect(mock.sent("POST", "/releases/1.0.0/quarantine")[0]?.body).toEqual({ reason: "Docking regressions" });
});

test("ends a quarantine and cannot deploy during one", async ({ page, mock }) => {
  mock.on("POST /releases/*/release", { json: data.release("1.2.0") });
  await page.goto("/releases/1.2.0");
  await expect(page.getByText("This release is quarantined")).toBeVisible();
  await expect(page.getByRole("link", { name: "Deploy this release" })).toHaveCount(0);
  await page.getByRole("button", { name: "End quarantine" }).click();
  await page.getByRole("dialog").getByRole("button", { name: "End quarantine of 1.2.0" }).click();
  await expect.poll(() => mock.sent("POST", "/releases/1.2.0/release").length).toBe(1);
});

test("compares two versions", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/releases/compare?a=1.0.0&b=1.1.0");
  await expect(page.getByText("20.0 KiB larger")).toBeVisible();
  await expect(page.getByRole("row", { name: "nav-core Health failures 3 5" })).toBeVisible();
  await page.getByLabel("To", { exact: true }).selectOption("1.0.0");
  await expect(page.getByText("Choose two different versions.")).toBeVisible();
});

test("Escape during an upload neither hides the refusal nor blocks the next try", async ({ page, mock }) => {
  mock.on("POST /releases", { ...refuse(422, "signature_invalid", "The Ed25519 signature does not verify."), delay: 1500 });
  await page.goto("/releases");
  const open = page.getByRole("button", { name: "Upload a release" });
  await open.click();
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Manifest").setInputFiles(file("manifest.json", JSON.stringify(data.manifest("1.3.0"))));
  await dialog.getByLabel("Signature").setInputFiles(file("manifest.sig", "c2ln"));
  await dialog.getByLabel("Artifact").setInputFiles(file("artifact.tar.gz", "tiny"));
  await dialog.getByRole("button", { name: "Upload release" }).click();
  for (let i = 0; i < 4; i++) await page.keyboard.press("Escape");
  await expect(dialog).toBeVisible();
  await expect(dialog.getByRole("alert")).toContainText("The Ed25519 signature does not verify.");
  await page.keyboard.press("Escape");
  await expect(dialog).toHaveCount(0);
  await expect(open).toBeEnabled();
  await open.click();
  await expect(dialog).toBeVisible();
});

test("does not count a revoked device as running a release", async ({ page, mock }) => {
  const [first, ...others] = data.devices().map((d) => ({ ...d, current_version: "1.0.0" }));
  mock.on("GET /devices", { json: { items: [{ ...first, revoked_at: data.ago(100) }, ...others] } });
  await page.goto("/releases/1.0.0");
  await expect(page.locator(".facts > div").filter({ hasText: "Running on" })).toContainText(`${others.length} devices`);
});
