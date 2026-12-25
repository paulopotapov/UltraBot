import * as THREE from "three";
import type { Floor } from "./plan";
import { cast, near, UV_REACH, type Robot } from "./simulation";

const RAYS = 180;

/** Light that the robots' lamps throw on the floor plan, read by every material of the scene. */
export const lightUniforms = {
  uvLight: { value: null as THREE.Texture | null },
  plan: { value: new THREE.Vector2(1, 1) },
};

/** Makes a material receive that light. Walls stop it, because the texture is drawn with rays that end at walls. */
export function lit<T extends THREE.MeshStandardMaterial>(material: T, extra?: (shader: THREE.WebGLProgramParametersWithUniforms) => void, share = 1): T {
  material.onBeforeCompile = (shader) => {
    Object.assign(shader.uniforms, lightUniforms);
    shader.vertexShader = shader.vertexShader
      .replace("#include <common>", "#include <common>\nvarying vec3 vPlace; varying vec3 vFacing;")
      .replace("#include <project_vertex>", "#include <project_vertex>\nvPlace = (modelMatrix * vec4(transformed, 1.0)).xyz; vFacing = normalize(mat3(modelMatrix) * objectNormal);");
    shader.fragmentShader = shader.fragmentShader
      .replace("#include <common>", "#include <common>\nvarying vec3 vPlace; varying vec3 vFacing; uniform sampler2D uvLight; uniform vec2 plan;")
      .replace(
        "#include <emissivemap_fragment>",
        `#include <emissivemap_fragment>
        vec2 spot = (vPlace.xz + vFacing.xz * 0.16) / plan;
        float rays = texture2D(uvLight, spot).r * ${share.toFixed(2)};
        float up = 0.75 + 0.25 * vFacing.y;
        totalEmissiveRadiance += diffuseColor.rgb * rays * vec3(0.07, 0.36, 1.0) * 1.95 * up;`,
      )
      // At grazing angles an edge can return a huge or invalid value, which the glow would spread over the picture.
      .replace(
        "#include <opaque_fragment>",
        `outgoingLight = min(outgoingLight, vec3(1.8));
        if (!(dot(outgoingLight, vec3(1.0)) >= 0.0)) outgoingLight = vec3(0.0);
        #include <opaque_fragment>`,
      );
    extra?.(shader);
  };
  return material;
}

/** Draws the light of each lamp from above, as a fan of rays cut off by the walls. */
export class UvLight {
  private target: THREE.WebGLRenderTarget;
  /** Where the light has been, fading slowly. */
  readonly trail: THREE.WebGLRenderTarget;
  private scene = new THREE.Scene();
  private fadeScene = new THREE.Scene();
  private camera: THREE.OrthographicCamera;
  private fans: THREE.Mesh<THREE.BufferGeometry, THREE.ShaderMaterial>[] = [];
  private fade: THREE.MeshBasicMaterial;
  private started = false;

  constructor(private floor: Floor) {
    const { width, depth } = floor;
    this.camera = new THREE.OrthographicCamera(0, width, depth, 0, -1, 1);
    lightUniforms.plan.value.set(width, depth);
    const fine = Math.min(25, 1400 / Math.max(width, depth));
    const size = [Math.ceil(width * fine), Math.ceil(depth * fine)] as const;
    const options = { type: THREE.HalfFloatType, format: THREE.RGBAFormat, depthBuffer: false } as const;
    this.target = new THREE.WebGLRenderTarget(...size, options);
    this.trail = new THREE.WebGLRenderTarget(...size, options);
    this.fade = new THREE.MeshBasicMaterial({ color: 0x000000, transparent: true, opacity: 0.02, depthTest: false });
    const sheet = new THREE.Mesh(new THREE.PlaneGeometry(width, depth), this.fade);
    sheet.position.set(width / 2, depth / 2, 0);
    sheet.material.side = THREE.DoubleSide;
    this.fadeScene.add(sheet);
    lightUniforms.uvLight.value = this.target.texture;
  }

  private fan(i: number) {
    let fan = this.fans[i];
    if (fan) return fan;
    const g = new THREE.BufferGeometry();
    g.setAttribute("position", new THREE.BufferAttribute(new Float32Array((RAYS + 1) * 3), 3).setUsage(THREE.DynamicDrawUsage));
    g.setIndex(Array.from({ length: RAYS }, (_, k) => [0, k + 1, ((k + 1) % RAYS) + 1]).flat());
    const m = new THREE.ShaderMaterial({
      uniforms: { centre: { value: new THREE.Vector2() }, power: { value: 0 } },
      vertexShader: "varying vec2 p; void main() { p = position.xy; gl_Position = projectionMatrix * vec4(position, 1.0); }",
      fragmentShader: `varying vec2 p; uniform vec2 centre; uniform float power;
        void main() { float d = distance(p, centre); float e = 1.0 - smoothstep(${(UV_REACH * 0.45).toFixed(2)}, ${UV_REACH.toFixed(2)}, d);
          gl_FragColor = vec4(vec3(power * e / (0.55 + d * d * 0.8)), 1.0); }`,
      blending: THREE.AdditiveBlending, depthTest: false, depthWrite: false, transparent: true, side: THREE.DoubleSide,
    });
    fan = new THREE.Mesh(g, m);
    fan.frustumCulled = false;
    this.fans[i] = fan;
    this.scene.add(fan);
    return fan;
  }

  render(renderer: THREE.WebGLRenderer, robots: Robot[], seconds: number) {
    this.fans.forEach((f) => (f.visible = false));
    robots.filter((r) => r.glow > 0.01).forEach((r, i) => {
      const fan = this.fan(i);
      fan.visible = true;
      const lines = near(this.floor.walls, r, UV_REACH);
      const at = fan.geometry.getAttribute("position") as THREE.BufferAttribute;
      at.setXYZ(0, r.x, r.z, 0);
      for (let k = 0; k < RAYS; k++) {
        const a = (k / RAYS) * Math.PI * 2;
        // A little into the wall, so that its near side is lit.
        const d = cast(lines, r, Math.sin(a), Math.cos(a), UV_REACH) + 0.06;
        at.setXYZ(k + 1, r.x + Math.sin(a) * d, r.z + Math.cos(a) * d, 0);
      }
      at.needsUpdate = true;
      fan.material.uniforms.centre?.value.set(r.x, r.z);
      if (fan.material.uniforms.power) fan.material.uniforms.power.value = r.glow;
    });
    const auto = renderer.autoClear;
    renderer.autoClear = true;
    renderer.setRenderTarget(this.target);
    renderer.render(this.scene, this.camera);
    renderer.autoClear = !this.started;
    this.started = true;
    renderer.setRenderTarget(this.trail);
    this.fade.opacity = Math.min(1, seconds * 0.035);
    renderer.render(this.fadeScene, this.camera);
    renderer.autoClear = false;
    for (const { material } of this.fans) if (material.uniforms.power) material.uniforms.power.value *= Math.min(1, seconds * 0.6);
    renderer.render(this.scene, this.camera);
    renderer.setRenderTarget(null);
    renderer.autoClear = auto;
  }

  dispose() {
    this.target.dispose();
    this.trail.dispose();
    this.fade.dispose();
    for (const f of this.fans) {
      f.geometry.dispose();
      f.material.dispose();
    }
  }
}
