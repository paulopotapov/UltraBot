import * as data from "./data";
import { SAMPLES, open, prepare, segment } from "../../src/map/plan";
import { CELL, FREE, OCCUPIED, Occupancy } from "../../src/map/occupancy";
import { Simulation, near, peopleOn, spread } from "../../src/map/simulation";
import { expect, test } from "./mock";

// Drawing in software is slow, so the map gets more time than other pages.
test.setTimeout(120_000);

test("the map follows the state that the server reports", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/map");
  await expect(page.locator(".map-canvas")).toBeVisible({ timeout: 60_000 });
  const robots = page.getByRole("region", { name: "Robots" });
  await expect(robots.getByRole("listitem")).toHaveCount(data.devices().length);
  await expect(page.getByText("Positions, laser, odometry, lamps and people are simulated in this browser, and the floor plan is")).toBeVisible();

  // Failed navigation, and offline: both stand still.
  await robots.getByRole("button", { name: /ubot-004/ }).click();
  await expect(robots.getByRole("heading", { name: "ubot-004" })).toBeVisible();
  await expect(robots.getByRole("definition").filter({ hasText: "Stopped where it was" })).toBeVisible({ timeout: 30_000 });
  await expect(robots.getByRole("listitem").filter({ hasText: "ubot-003" })).toContainText("Stopped where it was");

  // A running robot stops as soon as a message says that its navigation crashed.
  const first = robots.getByRole("listitem").filter({ hasText: "ubot-001" });
  await expect(first).not.toContainText("Stopped");
  const device = data.device(1);
  await mock.emit("device", { ...device, health: "degraded", services: device.services.map((s) => (s.name === "nav-core" ? { ...s, state: "backoff" } : s)) });
  await expect(first).toContainText("Stopped where it was", { timeout: 30_000 });
});

test("camera, pause and choice work without a mouse", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/map");
  await expect(page.locator(".map-canvas")).toBeVisible({ timeout: 60_000 });
  const follow = page.getByRole("button", { name: "Follow" });
  await follow.focus();
  await page.keyboard.press("Enter");
  await expect(follow).toHaveAttribute("aria-pressed", "true");
  await page.getByRole("button", { name: "Pause" }).press("Enter");
  await expect(page.getByRole("button", { name: "Play" })).toBeVisible();
});

test("each floor has its own robots, and choosing a robot shows its floor", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/map");
  await expect(page.locator(".map-canvas")).toBeVisible({ timeout: 60_000 });
  const robots = page.getByRole("region", { name: "Robots" });
  const second = page.getByRole("button", { name: "Floor 2" });
  await second.click();
  await expect(robots.getByRole("heading", { name: "ubot-002" })).toBeVisible();
  await robots.getByRole("button", { name: /ubot-001/ }).click();
  await expect(second).toHaveAttribute("aria-pressed", "false");
  await expect(robots.getByRole("definition").filter({ hasText: "Floor 1" })).toBeVisible({ timeout: 30_000 });
});

test("shows the fastest route to a place, and sends only the simulated robot", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.goto("/map");
  await expect(page.locator(".map-canvas")).toBeVisible({ timeout: 60_000 });
  const route = page.getByRole("group", { name: "Fastest route" });
  await route.getByRole("combobox").selectOption("Room 16");
  await expect(route).toContainText(/\d+\.\d m, \d+ s/, { timeout: 30_000 });
  const writes: string[] = [];
  page.on("request", (r) => r.method() !== "GET" && writes.push(r.url()));
  await route.getByRole("button", { name: "Send in the simulation" }).click();
  await expect(route).toContainText("to go", { timeout: 30_000 });
  await route.getByRole("button", { name: "Back to its round" }).click();
  await expect(route.getByRole("button", { name: "Send in the simulation" })).toBeVisible({ timeout: 30_000 });
  expect(writes).toEqual([]);

  await expect(page.getByRole("region", { name: /People encountered/ })).toContainText("The people are invented");
  await page.getByRole("checkbox", { name: "People" }).uncheck();
});

test("without 3D the list of robots still works", async ({ page, mock }) => {
  expect(mock.signedIn).toBe(true);
  await page.addInitScript(() => {
    HTMLCanvasElement.prototype.getContext = () => null;
  });
  // three.js reports the missing 3D support itself, as an error.
  page.removeAllListeners("console");
  await page.goto("/map");
  await expect(page.getByRole("alert")).toContainText("could not start the 3D view");
  await page.getByRole("button", { name: /ubot-002/ }).click();
  await expect(page.getByRole("heading", { name: "ubot-002" })).toBeVisible();
});

test("the scanner fills the grid, and odometry drifts away from the true place", () => {
  const { plan } = SAMPLES[0] as (typeof SAMPLES)[number];
  const simulation = new Simulation(plan, [{ id: "a", running: true, tone: "good" }]);
  const { floor } = simulation;
  const grid = new Occupancy(floor);
  const at = (x: number, z: number) => grid.cells[(Math.floor(z / CELL) * grid.columns + Math.floor(x / CELL)) * 4];
  const robot = simulation.robots[0];
  if (!robot) throw new Error("no robot");
  grid.sweep(robot, 720, 0);
  expect(at(robot.x, robot.z)).toBe(FREE);
  expect(at(0.1, 0.1)).toBe(0);
  expect(grid.occupied().length).toBeGreaterThan(20);
  // Every occupied cell is on a wall or on something that is shut.
  for (const p of grid.occupied()) expect(near([...floor.walls, ...floor.shut], p, CELL)).not.toHaveLength(0);
  grid.clear();
  expect(grid.occupied()).toEqual([]);
  grid.survey();
  expect(grid.occupied().every((p) => at(p.x, p.z) === OCCUPIED)).toBe(true);

  for (let t = 0; t < 30; t += 0.2) simulation.advance(0.2);
  expect(simulation.drift(robot).metres).toBeGreaterThan(0.1);
  expect(simulation.drift(robot).metres).toBeLessThan(6);
  expect(spread(5, [1, 9])).toEqual([0, 1, 1, 1, 1]);
  expect(spread(5, [1, 2])).toEqual([0, 1, 1]);
});

test("doors open the walls of a drawn plan, and the route becomes a round", () => {
  const wall = segment(0, 0, 10, 0);
  expect(open(wall, segment(4, 0, 5, 0))).toEqual([segment(0, 0, 4, 0), segment(5, 0, 10, 0)]);
  expect(open(wall, segment(0, 0, 2, 0))).toEqual([segment(2, 0, 10, 0)]);
  // Beside the wall, and across it.
  expect(open(wall, segment(4, 1, 5, 1))).toEqual([wall]);
  expect(open(wall, segment(4, -1, 4, 1))).toEqual([wall]);

  const line = prepare({ walls: [wall], doors: [], lifts: [], route: [{ x: 0, z: 2 }, { x: 10, z: 2 }] });
  expect(line.track).toHaveLength(2);
  expect(prepare({ walls: [], doors: [], lifts: [], route: [] }).track).toEqual([]);

  // On the invented floors, no robot drives through a wall, and each keeps moving along the route.
  for (const { plan } of SAMPLES) {
    const simulation = new Simulation(plan, Array.from({ length: 7 }, (_, i) => ({ id: String(i), running: true, tone: "good" as const })));
    let touched = 0;
    for (let t = 0; t < 600; t += 0.2) {
      simulation.advance(0.2);
      touched += simulation.robots.filter((r) => near(simulation.floor.walls, r, 0.31).length > 0).length;
    }
    expect(touched).toBe(0);
    for (const r of simulation.robots) expect(r.driven).toBeGreaterThan(150);
  }
});

test("the fastest route is never longer than the round, and robots keep away from people", () => {
  for (const { plan } of SAMPLES) {
    const units = Array.from({ length: 3 }, (_, i) => ({ id: String(i), running: true, tone: "good" as const }));
    const simulation = new Simulation(plan, units, peopleOn(plan));
    for (const { name } of simulation.floor.places) {
      const way = simulation.way("0", name);
      if (!way) throw new Error(`no way to ${name}`);
      if (way.usual) expect(way.metres).toBeLessThan(way.usual.metres + 1);
    }
    const goal = simulation.floor.places.at(-1)?.name ?? "";
    expect(simulation.send("0", goal)).toBe(true);
    expect(simulation.goal("0", goal)?.state).toBe("going");

    let arrived = false;
    let closest = Infinity;
    for (let t = 0; t < 600; t += 0.2) {
      simulation.advance(0.2);
      arrived ||= simulation.goal("0", goal)?.state === "there";
      for (const r of simulation.robots) {
        for (const p of simulation.people) {
          const d = Math.hypot(p.x - r.x, p.z - r.z);
          closest = Math.min(closest, d);
          // Closer than this there is no room for a wall in between, so the robot sees the person.
          if (d < 0.8) expect(r.lamp).toBe(false);
        }
      }
    }
    expect(arrived).toBe(true);
    expect(closest).toBeGreaterThan(0.45);
    expect(simulation.encounters.length).toBeGreaterThan(3);
    for (const r of simulation.robots) expect(r.driven).toBeGreaterThan(150);
  }
});
