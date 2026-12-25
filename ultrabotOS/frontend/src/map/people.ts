import * as THREE from "three";
import { Kit } from "./kit";
import { lit } from "./light";
import type { Person } from "./simulation";

type Part = "cloth";
const SCRUBS = ["#2f7f86", "#3f69a8", "#eceff2", "#2f7f86", "#7a5a8c", "#eceff2", "#3f69a8"];
const SKIN = ["#c99474", "#8a5a3f", "#e0b296", "#6f4632"];
const HAIR = ["#2a1c16", "#141214", "#5a3a22", "#8a8580"];

/** Plain figures, like those in an architect's model: a coat or scrubs, a head, and a walk. */
export class PersonModel {
  readonly group = new THREE.Group();
  private limbs: { hip: THREE.Group; knee?: THREE.Group; phase: number; swing: number }[] = [];
  private static cloth: THREE.MeshStandardMaterial | undefined;

  constructor(index: number) {
    const cloth = (PersonModel.cloth ??= lit(new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.85 })));
    const top = SCRUBS[index % SCRUBS.length] ?? "#ffffff";
    const coat = top === "#eceff2";
    const legs = coat ? "#39424d" : top;
    const skin = SKIN[index % SKIN.length] ?? "#c99474";
    const hair = HAIR[(index * 3) % HAIR.length] ?? "#222222";
    const make = (draw: (k: Kit<Part>) => void) => {
      const k = new Kit<Part>();
      draw(k);
      return k.build({ cloth });
    };
    const ball = (r: number) => new THREE.SphereGeometry(r, 20, 14);
    const torso = make((k) => {
      const shape = [[0, 0.86], [0.13, 0.87], [0.155, 0.93], [0.145, 1.08], [0.165, 1.28], [0.17, 1.38], [0.125, 1.45], [0.055, 1.48], [0, 1.48]];
      if (coat) shape.splice(0, 2, [0.15, 0.62], [0.17, 0.72]);
      k.add("cloth", new THREE.LatheGeometry(shape.map(([x, y]) => new THREE.Vector2(x, y)), 24).scale(1.18, 1, 0.76), top);
      k.rod("cloth", 0.048, 0.1, skin, [0, 1.45, 0.005]);
      k.add("cloth", ball(0.098).scale(0.88, 1.16, 1), skin, [0, 1.625, 0.015]);
      k.add("cloth", ball(0.106).scale(0.92, 1.05, 1), hair, [0, 1.655, -0.012]);
      if (index % 3 === 1) k.add("cloth", ball(0.045), hair, [0, 1.68, -0.115]);
    });
    this.group.add(torso);
    for (const side of [-1, 1]) {
      const thigh = make((k) => k.rod("cloth", 0.056, 0.42, legs, [side * 0.004, -0.42, 0], [0, 0, 0], 14, 0.082));
      const shin = make((k) => {
        k.rod("cloth", 0.046, 0.42, legs, [0, -0.41, 0], [0, 0, 0], 14, 0.058);
        k.add("cloth", ball(0.058), legs);
        k.box("cloth", [0.085, 0.07, 0.24], "#f2f4f5", [0, -0.47, 0.045], [0, 0, 0], 0.03);
      });
      shin.position.y = -0.42;
      thigh.add(shin);
      thigh.position.set(side * 0.085, 0.89, 0);
      const arm = make((k) => {
        k.add("cloth", ball(0.058), top);
        k.rod("cloth", 0.042, 0.29, top, [0, -0.29, 0], [0, 0, 0], 12, 0.056);
      });
      const fore = make((k) => {
        k.add("cloth", ball(0.041), coat ? top : skin);
        k.rod("cloth", 0.029, 0.25, coat ? top : skin, [0, -0.25, 0], [0, 0, 0], 12, 0.04);
        k.add("cloth", ball(0.04).scale(0.7, 1.25, 1), skin, [0, -0.29, 0]);
      });
      fore.position.y = -0.29;
      fore.rotation.x = -0.35;
      arm.add(fore);
      arm.position.set(side * 0.215, 1.375, 0);
      arm.rotation.z = side * 0.09;
      this.group.add(thigh, arm);
      this.limbs.push({ hip: thigh, knee: shin, phase: side > 0 ? 0 : Math.PI, swing: 0.5 }, { hip: arm, phase: side > 0 ? Math.PI : 0, swing: 0.38 });
    }
    this.group.scale.setScalar(0.96 + (index % 4) * 0.025);
  }

  update(p: Person) {
    const step = p.stride * 4.4;
    const effort = Math.min(1, p.speed / 0.9);
    this.group.position.set(p.x, Math.abs(Math.sin(step)) * 0.022 * effort, p.z);
    this.group.rotation.y = p.heading;
    for (const l of this.limbs) {
      l.hip.rotation.x = -Math.sin(step + l.phase) * l.swing * effort;
      if (l.knee) l.knee.rotation.x = Math.max(0, -Math.cos(step + l.phase)) * 0.85 * effort;
    }
  }
}
