import {
  BackSide,
  LinearFilter,
  LinearMipmapLinearFilter,
  SRGBColorSpace,
  TextureLoader,
  Vector2,
  Vector3,
} from 'three';
import schoolFragment from './school-shading.glsl';

const face = 1;
const eye = 2;
const detail = 3;
const body = 4;

// Material names and atlas assignments match src/characters/ellen.cpp.
const faceRules = [
  ['颜', { kind: face, outline: 0.55 }],
  ['颜2', { kind: face }],
  ...['目', '白目', '目光'].map((name) => [name, { kind: eye }]),
  ...['口线', '睫', '眉', '口舌', '齿', '目影', '二重', '二重影'].map((name) => [name, { kind: detail }]),
];
const sharedBodyRules = [
  ['肌', { kind: body, atlas: 0, outline: 0.68 }],
  ['尾', { kind: body, atlas: 0, outline: 0.95 }],
  ['髮', { kind: body, atlas: 1, outline: 0.85 }],
];
const schoolRules = new Map([
  ...faceRules,
  ...sharedBodyRules,
  ['袜', { kind: body, atlas: 1, outline: 0.90, stockings: true }],
  ['体2', { kind: body, atlas: 1, outline: 0.90 }],
  ['体', { kind: body, atlas: 2, outline: 0.95 }],
]);

const maidRules = new Map([
  ...faceRules,
  ...sharedBodyRules,
  ['体', { kind: body, atlas: 0, outline: 0.95 }],
  ['带', { kind: body, atlas: 0, outline: 0.95 }],
  ['头饰', { kind: body, atlas: 1, outline: 0.90 }],
  ['足', { kind: body, atlas: 1, outline: 0.90, stockings: true }],
]);

export async function loadOutfitShading(maid) {
  const materialRules = maid ? maidRules : schoolRules;
  const loader = new TextureLoader();
  async function load(name, { srgb = false, mips = true } = {}) {
    const texture = await loader.loadAsync('materials/' + name + '.png');
    // glTF and the desktop PNG sampler both use top-down UVs.
    texture.flipY = false;
    if (srgb) texture.colorSpace = SRGBColorSpace;
    texture.generateMipmaps = mips;
    texture.minFilter = mips ? LinearMipmapLinearFilter : LinearFilter;
    return { value: texture };
  }

  const [atlases, faceLightmap, matcapSocks, matcapMetal, charLut] = await Promise.all([
    Promise.all((maid ? [1, 2] : [1, 2, 3]).map(async (atlas) => {
      const [controlN, controlM, controlA] = await Promise.all(
        ['n', 'm', 'a'].map((type) => load((maid ? 'maid-' : '') + 'atlas' + atlas + '-' + type)),
      );
      return { controlN, controlM, controlA };
    })),
    load('face'),
    load('stockings', { srgb: true }),
    load('metal', { srgb: true }),
    load('lut', { mips: false }),
  ]);

  const viewport = { value: new Vector2() };
  const headForward = { value: new Vector3(0, 0, 1) };
  const headRight = { value: new Vector3(1, 0, 0) };

  function applyMaterial(material, rule, outline = 0) {
    const atlas = rule.atlas ?? 0;
    const stocking = rule.stockings ? 1 : 0;
    const outlined = outline > 0 ? 1 : 0;
    material.onBeforeCompile = (shader) => {
      shader.defines = {
        ...shader.defines,
        ZZZ_KIND: rule.kind,
        ZZZ_ATLAS: atlas,
        ZZZ_MAID: Number(maid),
        ZZZ_STOCKINGS: stocking,
        ZZZ_OUTLINE: outlined,
      };
      Object.assign(shader.uniforms, {
        ...atlases[atlas],
        faceLightmap,
        matcapSocks,
        matcapMetal,
        charLut,
        headForward,
        headRight,
      });

      shader.vertexShader = /* glsl */`
        varying vec3 zzzViewPosition;
        varying vec3 zzzViewNormal;
      ` + shader.vertexShader.replace('#include <project_vertex>', /* glsl */`
        #include <project_vertex>
        zzzViewPosition = mvPosition.xyz;
        zzzViewNormal = transformedNormal;
      `);
      if (outlined) {
        shader.uniforms.zzzViewport = viewport;
        shader.uniforms.zzzOutlineWidth = { value: outline * 0.55 };
        shader.vertexShader = /* glsl */`
          uniform vec2 zzzViewport;
          uniform float zzzOutlineWidth;
        ` + shader.vertexShader.replace('#include <project_vertex>', /* glsl */`
          #include <project_vertex>
          vec2 pxNormal = -transformedNormal.xy;
          float lengthPx = length(pxNormal);
          gl_Position.xy += pxNormal / max(lengthPx, 1e-5) *
              (zzzOutlineWidth * 2.0 / zzzViewport) * gl_Position.w;
          gl_Position.z += 0.00090 * gl_Position.w;
        `);
      }
      shader.fragmentShader = shader.fragmentShader.replace('void main() {', schoolFragment + '\nvoid main() {');
      shader.fragmentShader = shader.fragmentShader.replace(
        'vec3 outgoingLight = reflectedLight.indirectDiffuse;',
        'vec3 outgoingLight = shadeSchool(reflectedLight.indirectDiffuse, vMapUv);',
      );
    };
    material.customProgramCacheKey = () => [rule.kind, atlas, Number(maid), stocking, outlined].join(':');
  }

  const entries = [];
  const hairHighlights = [];
  let enhancedMode = true;
  let helmetEnabled = false;

  function setEnhanced(enabled) {
    enhancedMode = Boolean(enabled);
    for (const entry of entries) {
      entry.mesh.material = enhancedMode ? entry.enhancedMaterial : entry.standardMaterial;
      entry.mesh.visible = !entry.hiddenByHelmet || !helmetEnabled;
      if (entry.hull) entry.hull.visible = enhancedMode && entry.mesh.visible;
    }
    for (const mesh of hairHighlights) {
      mesh.visible = !enhancedMode;
    }
  }

  function apply(model) {
    const outlines = [];
    let updateHead = () => {};
    model.traverse((mesh) => {
      if (!mesh.isSkinnedMesh) return;
      const standardMaterial = mesh.material;
      const name = standardMaterial.name.replace(/^Studio /, '');
      if (name === '髮+') {
        // The embedded VRM export marks the translucent hair highlight as opaque.
        standardMaterial.transparent = true;
        standardMaterial.depthWrite = false;
        standardMaterial.forceSinglePass = true;
        hairHighlights.push(mesh);
        return;
      }

      const rule = materialRules.get(name);
      if (!rule) return;

      const enhancedMaterial = standardMaterial.clone();
      applyMaterial(enhancedMaterial, rule);
      const entry = { mesh, standardMaterial, enhancedMaterial, hiddenByHelmet: name === '头饰' };
      entries.push(entry);

      if (name === '颜') {
        updateHead = trackHead(mesh, headForward.value, headRight.value);
      }
      if (rule.outline) {
        const hullMaterial = standardMaterial.clone();
        hullMaterial.side = BackSide;
        applyMaterial(hullMaterial, rule, rule.outline);
        const hull = mesh.clone(false);
        hull.material = hullMaterial;
        hull.morphTargetInfluences = mesh.morphTargetInfluences;
        hull.frustumCulled = false;
        hull.renderOrder = 1;
        outlines.push([mesh.parent, hull]);
        entry.hull = hull;
      }
    });
    for (const [parent, outline] of outlines) parent.add(outline);
    setEnhanced(enhancedMode);
    return (camera) => {
      if (enhancedMode) updateHead(camera);
    };
  }

  return {
    apply,
    setEnhanced,
    setHelmet(enabled) {
      helmetEnabled = enabled;
      setEnhanced(enhancedMode);
    },
    viewport: viewport.value,
    dispose() {
      // The current materials are released with the model. Release the idle variants and control maps too.
      for (const entry of entries) {
        (enhancedMode ? entry.standardMaterial : entry.enhancedMaterial).dispose();
      }
      for (const uniforms of [...atlases, { faceLightmap, matcapSocks, matcapMetal, charLut }]) {
        for (const { value } of Object.values(uniforms)) value.dispose();
      }
    },
  };
}

function trackHead(mesh, headForward, headRight) {
  const { index, attributes: { uv, position, normal } } = mesh.geometry;
  const nose = [];
  const positive = [];
  const negative = [];
  for (const vertex of new Set(index.array)) {
    const u = uv.getX(vertex);
    const v = uv.getY(vertex);
    if (u >= 0.40 && u <= 0.60 && v >= 0.35 && v <= 0.62 && nose.length < 48) nose.push(vertex);
    if (v < 0.38 || v > 0.62) continue;
    if (u >= 0.65 && u <= 0.85 && positive.length < 48) positive.push(vertex);
    if (u >= 0.15 && u <= 0.35 && negative.length < 48) negative.push(vertex);
  }

  const start = new Vector3();
  const end = new Vector3();
  const normalOffset = new Vector3();
  const cheek = new Vector3();
  if (!nose.length || !positive.length || !negative.length) return () => {};

  return (camera) => {
    // Measure the live skinned face in the same atlas regions as the native renderer.
    headForward.set(0, 0, 0);
    for (const vertex of nose) {
      start.fromBufferAttribute(position, vertex);
      end.copy(start).add(normalOffset.fromBufferAttribute(normal, vertex));
      mesh.applyBoneTransform(vertex, start);
      mesh.applyBoneTransform(vertex, end);
      headForward.add(end.sub(start));
    }

    headRight.set(0, 0, 0);
    for (const vertex of positive) {
      headRight.add(mesh.getVertexPosition(vertex, cheek).multiplyScalar(1 / positive.length));
    }
    for (const vertex of negative) {
      headRight.sub(mesh.getVertexPosition(vertex, cheek).multiplyScalar(1 / negative.length));
    }

    headForward.transformDirection(mesh.matrixWorld).transformDirection(camera.matrixWorldInverse);
    headRight.transformDirection(mesh.matrixWorld).transformDirection(camera.matrixWorldInverse);
    headRight.addScaledVector(headForward, -headRight.dot(headForward)).normalize();
  };
}
