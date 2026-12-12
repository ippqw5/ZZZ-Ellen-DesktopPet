import { cp, mkdir, readFile, writeFile } from 'node:fs/promises';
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
const sourceModel = resolve(assets, 'ellen/models/standing/School.glb');
const output = resolve(here, 'build/assets/pet');

const io = new NodeIO().registerExtensions([KHRMaterialsUnlit]);
const source = await io.readAsJSON(sourceModel).catch((error) => {
  if (error.code === 'ENOENT') throw new Error('Missing standing school model: ' + sourceModel);
  throw error;
});

// Preserve attribution and spring bone physics from the source VRM while exporting a standard glTF.
const sourceVrm = source.json.extensions?.VRM;
const vrmMeta = sourceVrm?.meta;
const sourceNodes = source.json.nodes ?? [];
const sourceSprings = sourceVrm?.secondaryAnimation;
const vrmSpringBones = sourceSprings ? {
  pickupMargin: 0.02,
  colliderGroups: (sourceSprings.colliderGroups ?? []).map((group) => ({
    node: sourceNodes[group.node]?.name ?? '',
    colliders: (group.colliders ?? []).map((collider) => ({
      offset: [
        collider.offset?.x ?? 0,
        collider.offset?.y ?? 0,
        -(collider.offset?.z ?? 0),
      ],
      radius: collider.radius ?? 0,
    })),
  })),
  boneGroups: (sourceSprings.boneGroups ?? []).map((group) => ({
    comment: group.comment ?? '',
    center: group.center >= 0 ? (sourceNodes[group.center]?.name ?? null) : null,
    gravity: [
      (group.gravityDir?.x ?? 0) * (group.gravityPower ?? 0),
      (group.gravityDir?.y ?? -1) * (group.gravityPower ?? 0),
      -(group.gravityDir?.z ?? 0) * (group.gravityPower ?? 0),
    ],
    stiffness: group.stiffiness ?? 1,
    drag: group.dragForce ?? 0.4,
    radius: group.hitRadius ?? 0.02,
    colliderGroups: group.colliderGroups ?? [],
    bones: (group.bones ?? []).map((index) => sourceNodes[index]?.name ?? '').filter(Boolean),
  })),
} : null;
delete source.json.extensions?.VRM;
source.json.extensionsUsed = source.json.extensionsUsed?.filter((name) => name !== 'VRM');
const avatar = await io.readJSON(source);
const root = avatar.getRoot();
const rootExtras = { ...root.getExtras() };
if (vrmMeta) rootExtras.sourceVrmMeta = vrmMeta;
if (vrmSpringBones) rootExtras.vrmSpringBones = vrmSpringBones;
root.setExtras(rootExtras);

const animations = root.listAnimations();
const keptAnimations = new Set(['campus', 'relaxed', 'thinking', 'curious', 'drag']);
for (const name of keptAnimations) {
  if (!animations.some((animation) => animation.getName() === name)) {
    throw new Error('The ' + name + ' animation is missing from ' + sourceModel);
  }
}
for (const animation of animations) {
  if (!keptAnimations.has(animation.getName())) animation.dispose();
}

const keptMorphs = new Set(['まばたき', 'あ', 'い', 'う', 'え', 'お']);
for (const mesh of root.listMeshes()) {
  const extras = mesh.getExtras();
  const sourceNames = extras.targetNames ?? [];
  const keptIndices = [];
  const keptNames = [];
  for (let i = 0; i < sourceNames.length; i++) {
    if (keptMorphs.has(sourceNames[i])) {
      keptIndices.push(i);
      keptNames.push(sourceNames[i]);
    }
  }
  const keptSet = new Set(keptIndices);
  const weights = mesh.getWeights();
  mesh.setExtras({ ...extras, targetNames: keptNames });
  mesh.setWeights(weights.length ? keptIndices.map((i) => weights[i] ?? 0) : []);

  for (const primitive of mesh.listPrimitives()) {
    // Keep only blink + vowel lip-sync morphs and vertices referenced by this draw.
    for (const [index, target] of primitive.listTargets().entries()) {
      if (!keptSet.has(index)) target.dispose();
    }
    const buffer = primitive.getIndices().getBuffer();
    compactPrimitive(primitive);
    primitive.getIndices().setBuffer(buffer);
  }
}
for (const material of root.listMaterials()) {
  material.getBaseColorTextureInfo()?.setMinFilter(TextureInfo.MinFilter.LINEAR_MIPMAP_LINEAR);
}

await avatar.transform(prune({ propertyTypes: [PropertyType.ACCESSOR], keepAttributes: true }));
await Promise.all(root.listTextures().map(async (texture) => {
  const image = await sharp(Buffer.from(texture.getImage()))
    .resize(1024, 1024, { fit: 'inside', withoutEnlargement: true })
    .png()
    .toBuffer();
  texture.setImage(image).setMimeType('image/png');
}));
const materials = resolve(output, 'materials');
const textures = resolve(assets, 'ellen/textures');
await mkdir(materials, { recursive: true });
const atlasJobs = [1, 2, 3].flatMap((atlas) => ['N', 'M', 'A'].map(async (type) => {
  const sourceMap = resolve(textures, 'school', 'EllenOnCampus_Body_' + atlas + '_' + type + '.png');
  const outputMap = resolve(materials, 'atlas' + atlas + '-' + type.toLowerCase() + '.png');
  await sharp(sourceMap)
    .resize(1024, 1024, { fit: 'inside', withoutEnlargement: true, kernel: type === 'M' ? 'nearest' : 'lanczos3' })
    .png()
    .toFile(outputMap);
}));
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
  ...atlasJobs,
  ...Object.entries(sharedMaps).map(([name, input]) => cp(input, resolve(materials, name))),
  ...voiceJobs,
]);
await Promise.all([
  writeFile(resolve(voicesOutput, 'mapping.json'), JSON.stringify(mapping)),
  writeFile(resolve(voicesOutput, 'lipsync.json'), JSON.stringify({ fps: 30, clips: lipSyncClips })),
  io.write(resolve(output, 'School.glb'), avatar),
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
