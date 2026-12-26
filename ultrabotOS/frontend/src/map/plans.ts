import { SAMPLES } from "./plan";

/**
 * `floors.json` in the folder of the dashboard holds the plans of a real building. Git ignores it, because this
 * repository is public. Without it, the build has the invented floors. The demonstration, which anybody may open,
 * replaces this whole file by `demo/plans.ts` and so never contains the plans of a real building.
 */
export const real: unknown = Object.values(import.meta.glob("../../floors.json", { eager: true, import: "default" }))[0];
export const invented = SAMPLES;
