import { access, cp, mkdir, readFile, writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
import { NodeIO, PropertyType, TextureInfo } from '@gltf-transform/core';
import { KHRMaterialsUnlit } from '@gltf-transform/extensions';
import { compactPrimitive, prune } from '@gltf-transform/functions';
import { build } from 'esbuild';
import sharp from 'sharp';

const here = fileURLToPath(new URL('.', import.meta.url));
const { values } = parseArgs({ options: { assets: { type: 'string' } } });
const assets = values.assets ? resolve(values.assets) : resolve(here, '../../assets');
const output = resolve(here, 'build/assets/pet');

const io = new NodeIO().registerExtensions([KHRMaterialsUnlit]);
const outfits = [
  { model: 'School', pickupMargin: 0.02, maps: ['EllenOnCampus_Body_1', 'EllenOnCampus_Body_2', 'EllenOnCampus_Body_3'] },
  { model: 'Maid', pickupMargin: 0.045, maps: ['Ellen_Body_Map1', 'Ellen_Body_Map2'] },
];
const standingClips = ['campus', 'relaxed', 'thinking', 'curious', 'drag'];
const seatClip = 'classroom_transition';
const faceMorphs = ['まばたき', 'あ', 'い', 'う', 'え', 'お'];
const helmetMorphs = {
  HelmetUpper: { '困る': 0.85, '上': 0.15, '眼角下': 0.70, 'びっくり右': 0.55, 'びっくり左': 0.55 },
  HelmetMouth: { '▲': 0.58, '口横狭め': 0.70, '口角下げ': 0.18 },
};

function preserveVrm(source, pickupMargin) {
  const vrm = source.json.extensions?.VRM;
  if (!vrm) return;
  const nodes = source.json.nodes ?? [];
  const springs = vrm.secondaryAnimation;
  source.json.extras = {
    ...source.json.extras,
    sourceVrmMeta: vrm.meta,
    vrmSpringBones: springs && {
      pickupMargin,
      colliderGroups: (springs.colliderGroups ?? []).map((group) => ({
        node: nodes[group.node]?.name ?? '',
        colliders: (group.colliders ?? []).map((collider) => ({
          offset: [
            collider.offset?.x ?? 0,
            collider.offset?.y ?? 0,
            -(collider.offset?.z ?? 0),
          ],
          radius: collider.radius ?? 0,
        })),
      })),
      boneGroups: (springs.boneGroups ?? []).map((group) => ({
        comment: group.comment ?? '',
        center: group.center >= 0 ? (nodes[group.center]?.name ?? null) : null,
        gravity: [
          (group.gravityDir?.x ?? 0) * (group.gravityPower ?? 0),
          (group.gravityDir?.y ?? -1) * (group.gravityPower ?? 0),
          -(group.gravityDir?.z ?? 0) * (group.gravityPower ?? 0),
        ],
        stiffness: group.stiffiness ?? 1,
        drag: group.dragForce ?? 0.4,
        radius: group.hitRadius ?? 0.02,
        colliderGroups: group.colliderGroups ?? [],
        bones: (group.bones ?? []).map((index) => nodes[index]?.name ?? '').filter(Boolean),
      })),
    },
  };
  delete source.json.extensions.VRM;
  source.json.extensionsUsed = source.json.extensionsUsed?.filter((name) => name !== 'VRM');
}

function trimMorphs(document, mesh) {
  const extras = mesh.getExtras();
  const names = extras.targetNames ?? [];
  const retained = names.map((name, i) => faceMorphs.includes(name) || name.startsWith('Seated_') ? i : -1)
    .filter((i) => i >= 0);
  const composites = Object.entries(helmetMorphs).map(([name, terms]) => ({
    name,
    terms: Object.entries(terms).map(([morph, weight]) => [names.indexOf(morph), weight])
      .filter(([index]) => index >= 0),
  })).filter(({ terms }) => terms.length);
  const combinedIndices = new Set(composites.flatMap(({ terms }) => terms.map(([i]) => i)));
  const kept = new Set([...retained, ...combinedIndices]);
  const weights = mesh.getWeights();
  mesh.setExtras({ ...extras, targetNames: [...retained.map((i) => names[i]), ...composites.map(({ name }) => name)] });
  if (weights.length) mesh.setWeights([...retained.map((i) => weights[i] ?? 0), ...composites.map(() => 0)]);

  for (const primitive of mesh.listPrimitives()) {
    const targets = primitive.listTargets();
    for (const [i, target] of targets.entries()) {
      if (!kept.has(i)) target.dispose();
    }
    const buffer = primitive.getAttribute('POSITION').getBuffer();
    compactPrimitive(primitive);
    primitive.getIndices().setBuffer(buffer);
    // Bake the two expression groups to limit the morph texture size in WebGL.
    for (const { name, terms } of composites) {
      const composite = document.createPrimitiveTarget().setName(name);
      for (const semantic of ['POSITION', 'NORMAL']) {
        const sources = terms.map(([i, weight]) => [targets[i].getAttribute(semantic)?.getArray(), weight])
          .filter(([values]) => values);
        if (!sources.length) continue;
        const values = new Float32Array(sources[0][0].length);
        for (const [source, weight] of sources) {
          for (let i = 0; i < values.length; i++) values[i] += source[i] * weight;
        }
        composite.setAttribute(semantic, document.createAccessor().setType('VEC3').setArray(values).setBuffer(buffer));
      }
      primitive.addTarget(composite);
    }
    for (const i of combinedIndices) targets[i].dispose();
  }
}

async function requireModel(path) {
  await access(path).catch((error) => {
    if (error.code === 'ENOENT') throw new Error('Missing Android model: ' + path + '. Specify the asset root with --assets.');
    throw error;
  });
}

async function prepareAvatar(outfit, seated) {
  const layout = seated ? 'classroom' : 'standing';
  const path = resolve(assets, 'ellen/models', layout, outfit.model + '.glb');
  await requireModel(path);
  const source = await io.readAsJSON(path);
  preserveVrm(source, outfit.pickupMargin);
  const document = await io.readJSON(source);
  const root = document.getRoot();
  const clips = seated ? [seatClip] : standingClips;
  for (const name of clips) {
    if (!root.listAnimations().some((animation) => animation.getName() === name)) {
      throw new Error('The ' + name + ' animation is missing from ' + path);
    }
  }
  for (const animation of root.listAnimations()) {
    if (!clips.includes(animation.getName())) animation.dispose();
  }
  if (seated) {
    for (const node of root.listNodes()) {
      const name = node.getName();
      if (name === 'Classroom_Static' || name.startsWith('Curtain_') || name === 'Classroom Motion Camera') node.dispose();
    }
    const unlit = document.createExtension(KHRMaterialsUnlit);
    for (const node of root.listNodes()) {
      if (!node.getSkin()) continue;
      for (const primitive of node.getMesh().listPrimitives()) {
        const material = primitive.getMaterial();
        material.setExtension('KHR_materials_unlit', unlit.createUnlit());
      }
    }
  }
  for (const node of root.listNodes()) {
    if (node.getSkin()) trimMorphs(document, node.getMesh());
  }
  await document.transform(prune({
    keepLeaves: true,
    keepAttributes: true,
    keepSolidTextures: true,
    // Standing VRM skeleton roots and their spring-bone names are used at runtime.
    ...(seated ? {} : { propertyTypes: [PropertyType.ACCESSOR] }),
  }));
  for (const material of root.listMaterials()) {
    material.getBaseColorTextureInfo()?.setMinFilter(TextureInfo.MinFilter.LINEAR_MIPMAP_LINEAR);
  }
  await Promise.all(root.listTextures().map(async (texture) => {
    const image = await sharp(Buffer.from(texture.getImage()))
      .resize(1024, 1024, { fit: 'inside', withoutEnlargement: true })
      .png()
      .toBuffer();
    texture.setImage(image).setMimeType('image/png');
  }));
  await io.write(resolve(output, outfit.model + (seated ? '-Seated' : '') + '.glb'), document);
}

const materials = resolve(output, 'materials');
const textures = resolve(assets, 'ellen/textures');
await mkdir(materials, { recursive: true });
const helmetPath = resolve(assets, 'ellen/models/accessories/watermelon_helmet.glb');
await requireModel(helmetPath);
for (const outfit of outfits) {
  await prepareAvatar(outfit, false);
  await prepareAvatar(outfit, true);
}

const atlasJobs = outfits.flatMap(({ model, maps }) => {
  const outfit = model.toLowerCase();
  const prefix = outfit === 'maid' ? 'maid-' : '';
  return maps.flatMap((map, i) => ['N', 'M', 'A'].map(async (type) => {
    const sourceMap = resolve(textures, outfit, map + '_' + type + '.png');
    const outputMap = resolve(materials, prefix + 'atlas' + (i + 1) + '-' + type.toLowerCase() + '.png');
    await sharp(sourceMap)
      .resize(1024, 1024, { fit: 'inside', withoutEnlargement: true, kernel: type === 'M' ? 'nearest' : 'lanczos3' })
      .png()
      .toFile(outputMap);
  }));
});
const sharedMaps = {
  'face.png': resolve(textures, 'shared/Female_Face_Lightmap.png'),
  'stockings.png': resolve(textures, 'stockings/MatCap.png'),
  'metal.png': resolve(textures, 'shared/Eff_MatCap_019.png'),
  'lut.png': resolve(here, '../../shaders/InternalLut_Char_1024x32.png'),
};

function decodeWavMono(buffer) {
  if (buffer.length < 12 || buffer.toString('ascii', 0, 4) !== 'RIFF' || buffer.toString('ascii', 8, 12) !== 'WAVE') {
    throw new Error('Expected a RIFF/WAVE file');
  }
  let fmt = null;
  let data = null;
  for (let offset = 12; offset + 8 <= buffer.length;) {
    const id = buffer.toString('ascii', offset, offset + 4);
    const size = buffer.readUInt32LE(offset + 4);
    const start = offset + 8;
    if (id === 'fmt ') fmt = buffer.subarray(start, start + size);
    if (id === 'data') data = buffer.subarray(start, start + size);
    offset = start + size + (size & 1);
  }
  if (!fmt || !data) throw new Error('Missing WAV fmt or data chunk');
  let formatTag = fmt.readUInt16LE(0);
  const channels = fmt.readUInt16LE(2);
  const rate = fmt.readUInt32LE(4);
  const bits = fmt.readUInt16LE(14);
  if (formatTag === 0xfffe && fmt.length >= 40) formatTag = fmt.readUInt32LE(24);
  const sampleBytes = bits >> 3;
  const frameCount = Math.floor(data.length / (channels * sampleBytes));
  const mono = new Float32Array(frameCount);
  for (let i = 0; i < frameCount; i++) {
    let sum = 0;
    for (let ch = 0; ch < channels; ch++) {
      const pos = (i * channels + ch) * sampleBytes;
      let val = 0;
      if (formatTag === 3 && bits === 32) val = data.readFloatLE(pos);
      else if (bits === 16) val = data.readInt16LE(pos) / 32768;
      else if (bits === 8) val = (data.readUInt8(pos) - 128) / 128;
      else if (bits === 24) {
        const raw = data[pos] | (data[pos + 1] << 8) | (data[pos + 2] << 16);
        val = ((raw & 0x800000) ? (raw | ~0xffffff) : raw) / 8388608;
      }
      sum += Number.isFinite(val) ? Math.max(-1, Math.min(1, val)) : 0;
    }
    mono[i] = sum / channels;
  }
  return { rate, mono };
}

function computeLipSyncFrames(buffer, fps = 30) {
  const { rate, mono } = decodeWavMono(buffer);
  const radius = Math.floor(rate / 65);
  const aCoeff = 1 - Math.exp((-2 * Math.PI * 590) / rate);
  const bCoeff = 1 - Math.exp((-2 * Math.PI * 1700) / rate);
  const duration = mono.length / rate;
  const count = Math.max(1, Math.ceil(duration * fps));
  const frames = [];
  for (let f = 0; f < count; f++) {
    const cursor = Math.floor((f / fps) * rate);
    const begin = Math.max(0, cursor - radius);
    const end = Math.min(mono.length, cursor + radius);
    if (begin >= end) {
      frames.push(0, 0, 0, 0, 0);
      continue;
    }
    let low = 0, mid = 0, energy = 0, lowPower = 0, middlePower = 0, highPower = 0;
    for (let i = begin; i < end; i++) {
      const s = mono[i];
      low += aCoeff * (s - low);
      mid += bCoeff * (s - mid);
      energy += s * s;
      lowPower += low * low;
      const band = mid - low;
      middlePower += band * band;
      const hi = s - mid;
      highPower += hi * hi;
    }
    const rms = Math.sqrt(energy / (end - begin));
    const strength = Math.max(0, Math.min(1, (rms - 0.009) * 6));
    if (strength === 0) {
      frames.push(0, 0, 0, 0, 0);
      continue;
    }
    const body = Math.sqrt(lowPower);
    const center = Math.sqrt(middlePower);
    const bright = Math.sqrt(highPower);
    const total = body + center + bright || 1;
    const opened = Math.max(0, Math.min(1, (center * 2.2) / total + strength * 0.38));
    const spread = Math.max(0, Math.min(1, ((bright + center * 0.6) * 1.8) / total));
    frames.push(
      Math.round(strength * opened * 0.82 * 255),
      Math.round(strength * (1 - opened) * spread * 255),
      Math.round(strength * (1 - opened) * (1 - spread) * 255),
      Math.round(strength * opened * spread * 0.18 * 255),
      Math.round(strength * opened * (1 - spread) * 0.18 * 255),
    );
  }
  return frames;
}

const voicesSource = resolve(assets, 'ellen/voices');
const voicesOutput = resolve(output, 'voices');
await mkdir(voicesOutput, { recursive: true });
const mapping = JSON.parse(await readFile(resolve(voicesSource, 'mapping.json'), 'utf8'));
const catalog = JSON.parse(await readFile(resolve(voicesSource, 'catalog.json'), 'utf8'));
const catalogById = new Map((catalog.voices ?? []).map((entry) => [entry.id, entry]));
const usedVoiceIds = [...new Set((mapping.triggers ?? []).flatMap((t) => t.voices ?? []))];
const lipSyncClips = {};
const voiceJobs = usedVoiceIds.map(async (id) => {
  const entry = catalogById.get(id);
  if (!entry) throw new Error('Missing voice catalog entry: ' + id);
  const srcPath = resolve(voicesSource, entry.file);
  const wav = await readFile(srcPath);
  lipSyncClips[id] = computeLipSyncFrames(wav, 30);
  await writeFile(resolve(voicesOutput, id + '.wav'), wav);
});

await Promise.all([
  cp(helmetPath, resolve(output, 'watermelon_helmet.glb')),
  ...atlasJobs,
  ...Object.entries(sharedMaps).map(([name, input]) => cp(input, resolve(materials, name))),
  ...voiceJobs,
]);
await Promise.all([
  writeFile(resolve(voicesOutput, 'mapping.json'), JSON.stringify(mapping)),
  writeFile(resolve(voicesOutput, 'lipsync.json'), JSON.stringify({ fps: 30, clips: lipSyncClips })),
  cp(resolve(here, 'index.html'), resolve(output, 'index.html')),
  cp(resolve(here, 'node_modules/three/LICENSE'), resolve(output, 'three-LICENSE.txt')),
  build({
    entryPoints: [resolve(here, 'renderer.js')],
    outfile: resolve(output, 'renderer.js'),
    bundle: true,
    minify: true,
    format: 'iife',
    target: 'chrome90',
    loader: { '.glsl': 'text' },
  }),
]);
console.log('Prepared Android renderer in ' + output);
