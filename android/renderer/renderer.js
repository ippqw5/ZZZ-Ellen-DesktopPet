import {
  AnimationMixer,
  Box3,
  Euler,
  Quaternion,
  DirectionalLight,
  HemisphereLight,
  OrthographicCamera,
  Scene,
  Vector3,
  WebGLRenderer,
} from 'three';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import { loadOutfitShading } from './school-shading.js';
import { createSpringBones } from './spring-bones.js';

let frameInterval = 1000 / 30;
const springStep = 1 / 60;
const idleSlotSeconds = 30;
const idleBlendSeconds = 1;
const pickupTransition = 0.28;
const idleClipNames = ['campus', 'relaxed', 'thinking', 'curious'];
const vowelMorphNames = ['あ', 'い', 'う', 'え', 'お'];
const canvas = document.querySelector('canvas');
const camera = new OrthographicCamera(-1, 1, 1, -1, 0.1, 10);
const scene = new Scene();
const loader = new GLTFLoader();
const light = new DirectionalLight(0xffffff, 1.5);
light.position.set(1, 3, -4);
scene.add(light, new HemisphereLight(0xfff6ed, 0x909bb6, 1.5));

let renderer;
let outfit;
let loadingOutfit = false;
let helmetAsset;
let requestedMaid = false;
let requestedHelmet = false;
let requestedSeat = false;
let seatTime = 0;
let mixer;
let idleActions = [];
let activeIdleSlot = 0;
let lockedIdleSlot = -1;
let manualBlendFromSlot = -1;
let manualBlendStartTime = -1;
let dragAction;
let springBones;
let springAccumulator = 0;
let springInitialized = false;
let lipSyncData = { fps: 30, clips: {} };
let lipSyncClip = null;
let lipSyncStartMs = 0;
const currentMouth = [0, 0, 0, 0, 0];
let cameraYaw = 0;
let cameraPitch = 0;
let appliedPickupWeight = -1;
let frameRequest = 0;
let frameObserver = null;
let beforeRenderHook = null;
let firstFrameMs = null;
let lastFrame;
let nextFrameAt;
let idleTime = 0;
let nativePaused = false;
let enhancedRendering = true;
let held = false;
let pickupWeight = 0;
let pickupStartWeight = 0;
let pickupStartTime = 0;

function smoothstep(t) {
  const x = Math.max(0, Math.min(1, t));
  return x * x * (3 - 2 * x);
}

function updateActionWeights(nowSeconds) {
  if (!idleActions.length || !dragAction) return;
  const target = held ? 1 : 0;
  const phase = smoothstep((nowSeconds - pickupStartTime) / pickupTransition);
  pickupWeight = pickupStartWeight + (target - pickupStartWeight) * phase;

  const autoSlot = Math.floor(nowSeconds / idleSlotSeconds) % idleActions.length;
  const slot = lockedIdleSlot >= 0 ? lockedIdleSlot : autoSlot;
  const slotPhase = nowSeconds % idleSlotSeconds;
  if (slot !== activeIdleSlot) {
    manualBlendFromSlot = activeIdleSlot;
    manualBlendStartTime = nowSeconds;
    activeIdleSlot = slot;
    idleActions[slot].reset().play();
    window.ellenNative?.onIdleChanged(idleClipNames[slot]);
  }

  const idleWeight = 1 - pickupWeight;
  let blending = false;
  let prevSlot = -1;
  let currentFactor = 1;
  if (manualBlendFromSlot >= 0 && manualBlendFromSlot !== slot && (nowSeconds - manualBlendStartTime) < idleBlendSeconds) {
    blending = true;
    prevSlot = manualBlendFromSlot;
    currentFactor = Math.max(0, Math.min(1, (nowSeconds - manualBlendStartTime) / idleBlendSeconds));
  } else if (lockedIdleSlot < 0 && nowSeconds >= idleSlotSeconds && slotPhase < idleBlendSeconds) {
    blending = true;
    prevSlot = (slot + idleActions.length - 1) % idleActions.length;
    currentFactor = slotPhase / idleBlendSeconds;
  }

  for (let i = 0; i < idleActions.length; i++) {
    let w = 0;
    if (i === slot) {
      w = idleWeight * currentFactor;
    } else if (blending && i === prevSlot) {
      w = idleWeight * (1 - currentFactor);
    }
    idleActions[i].setEffectiveWeight(w);
  }
  dragAction.setEffectiveWeight(pickupWeight);

  if (Math.abs(pickupWeight - appliedPickupWeight) > 1e-4) {
    applyCameraFraming();
  }
}

window.ellenPet = {
  firstFrameMs() {
    return firstFrameMs;
  },
  setFrameObserver(observer, beforeRender = null) {
    frameObserver = observer;
    beforeRenderHook = observer ? beforeRender : null;
  },
  // Debug benchmarks may lift the 30 FPS cap; 0 renders on every display refresh.
  setFrameRateCap(fps) {
    frameInterval = fps > 0 ? 1000 / fps : 0;
    nextFrameAt = 0;
  },
  setPaused(paused) {
    nativePaused = paused;
    if (!paused) {
      springInitialized = false;
      springAccumulator = 0;
    }
    syncAnimation();
  },
  setHeld(nextHeld) {
    const next = Boolean(nextHeld);
    if (held === next) return;
    if (next && outfit?.seat.model.visible) setSeatTime(0);
    updateActionWeights(idleTime);
    pickupStartWeight = pickupWeight;
    pickupStartTime = idleTime;
    if (next && pickupWeight === 0 && dragAction) {
      dragAction.reset().play();
    }
    held = next;
  },
  startLipSync(voiceId) {
    const frames = lipSyncData.clips?.[voiceId];
    if (frames && frames.length >= 5) {
      lipSyncClip = frames;
      lipSyncStartMs = performance.now();
    } else {
      lipSyncClip = null;
    }
  },
  startLipSyncFrames(frames) {
    if (Array.isArray(frames) && frames.length >= 5) {
      lipSyncClip = frames;
      lipSyncStartMs = performance.now();
    } else {
      lipSyncClip = null;
    }
  },
  stopLipSync() {
    lipSyncClip = null;
  },
  setEnhancedRendering(enabled) {
    enhancedRendering = Boolean(enabled);
    if (outfit) {
      outfit.shading.setEnhanced(enhancedRendering);
      render();
    }
  },
  setCamera(yaw, pitch) {
    cameraYaw = yaw;
    cameraPitch = pitch;
    applyCameraFraming();
  },
  setAppearance(maid, helmet, seated) {
    requestedMaid = Boolean(maid);
    requestedHelmet = Boolean(helmet);
    requestedSeat = Boolean(seated);
    if (outfit) applyHelmet();
    if (helmetAsset) refreshOutfit().catch(showLoadError);
  },
  setMotion(name) {
    if (!name || name === 'auto') {
      lockedIdleSlot = -1;
      return;
    }
    const idx = idleClipNames.indexOf(String(name).toLowerCase());
    if (idx >= 0) {
      lockedIdleSlot = idx;
    }
  },
};

document.addEventListener('visibilitychange', syncAnimation);
window.addEventListener('resize', resize);

function activeRig() {
  return outfit.seat.model.visible ? outfit.seat : outfit.standing;
}

function applyCameraFraming() {
  if (!outfit) return;
  const width = canvas.clientWidth;
  const height = canvas.clientHeight;
  if (width === 0 || height === 0) return;

  const rig = activeRig();
  const w = pickupWeight;
  const fit = rig === outfit.seat ? rig.fit : rig.idleFit[Number(requestedHelmet)];
  const drag = rig === outfit.seat ? fit : rig.dragFit[Number(requestedHelmet)];
  // Reproject the cached pose bounds, including the chair and tail, at the new angle.
  const bounds = fit.clone();
  bounds.min.lerp(drag.min, w);
  bounds.max.lerp(drag.max, w);
  const center = bounds.getCenter(new Vector3());
  const offset = new Vector3(0.50, 0.22, -4);
  const elevation = Math.atan2(offset.y, Math.hypot(offset.x, offset.z)) + cameraPitch;
  offset.setFromSphericalCoords(offset.length(), Math.PI / 2 - elevation,
      Math.atan2(offset.x, offset.z) + cameraYaw);
  camera.position.copy(center).add(offset);
  camera.lookAt(center);
  camera.updateMatrixWorld();
  const { x: boundsX, y: boundsY } = bounds.applyMatrix4(camera.matrixWorldInverse).getSize(new Vector3());
  const aspect = width / height;
  const halfHeight = Math.max(boundsY / 0.92, boundsX / (aspect * 0.90)) / 2;
  camera.left = -halfHeight * aspect;
  camera.right = halfHeight * aspect;
  camera.top = halfHeight;
  camera.bottom = -halfHeight;
  camera.updateProjectionMatrix();
  appliedPickupWeight = w;
}

function resize() {
  if (!outfit) return;
  const width = canvas.clientWidth;
  const height = canvas.clientHeight;
  if (width === 0 || height === 0) return;

  applyCameraFraming();
  renderer.setSize(width, height, false);
  renderer.getDrawingBufferSize(outfit.shading.viewport);
  render();
}

function configureRig(asset, seated) {
  const model = asset.scene;
  const head = model.getObjectByName('頭');
  const morphs = [];
  let face;

  model.traverse((mesh) => {
    if (!mesh.isSkinnedMesh) return;
    // The tail can move outside the bind-pose bounds.
    mesh.frustumCulled = false;
    if (/^(Studio )?颜$/.test(mesh.material.name)) face = mesh;

    const indices = mesh.morphTargetDictionary ?? {};
    const fits = Object.keys(indices).filter((name) => name.startsWith('Seated_'));
    morphs.push({
      influences: mesh.morphTargetInfluences,
      blink: indices['まばたき'],
      vowels: vowelMorphNames.map((name) => indices[name]),
      helmetUpper: indices.HelmetUpper,
      helmetMouth: indices.HelmetMouth,
      fitX: indices[fits[0]],
      fitY: indices[fits[1]],
    });
  });

  const helmet = helmetAsset.scene.clone();
  // The standing VRM and the exported seated rig use different head-local axes.
  if (seated) helmet.rotation.x = -Math.PI / 2;
  else helmet.rotation.y = Math.PI;
  head.add(helmet);
  if (face) {
    model.updateMatrixWorld(true);
    const vertex = new Vector3();
    let min = Infinity;
    let max = -Infinity;
    for (let i = 0; i < face.geometry.attributes.position.count; i++) {
      face.getVertexPosition(i, vertex);
      head.worldToLocal(face.localToWorld(vertex));
      min = Math.min(min, vertex.x);
      max = Math.max(max, vertex.x);
    }
    helmet.scale.setScalar(Math.max(0.85, Math.min(1.15, (max - min) / 0.1554)));
  }

  return { model, morphs, helmet };
}

function computeBounds(model) {
  model.updateMatrixWorld(true);
  const box = new Box3();
  model.traverseVisible((mesh) => {
    if (!mesh.isMesh) return;
    if (mesh.isSkinnedMesh) mesh.computeBoundingBox();
    else if (!mesh.geometry.boundingBox) mesh.geometry.computeBoundingBox();
    box.union((mesh.boundingBox ?? mesh.geometry.boundingBox).clone().applyMatrix4(mesh.matrixWorld));
  });
  return box;
}

function fitStandingRig(rig) {
  function fitPose() {
    rig.helmet.visible = false;
    const bare = computeBounds(rig.model);
    rig.helmet.visible = true;
    const equipped = computeBounds(rig.model);
    return [bare, equipped];
  }

  rig.idleFit = fitPose();
  // Sample the lifted pose so the raised tail stays unclipped during drags.
  for (const action of idleActions) action.setEffectiveWeight(0);
  dragAction.setEffectiveWeight(1);
  mixer.update(0.35);
  rig.dragFit = fitPose();
  for (const frame of rig.dragFit) {
    const padding = (frame.max.y - frame.min.y) * 0.03;
    frame.min.y -= padding;
    frame.max.y += padding;
  }

  dragAction.reset().setEffectiveWeight(0).play();
  for (let i = 0; i < idleActions.length; i++) {
    idleActions[i].reset().setEffectiveWeight(i === 0 ? 1 : 0).play();
  }
  mixer.update(0);
}

// Match Scene::animateSeatTransition. Keep the sampled pose separate from the
// additive rotations because Three.js skips unchanged tracks on a paused action.
function createSeatIdle(model) {
  const bones = new Map();
  model.traverse((node) => {
    if (node.isBone) bones.set(node.userData.name, node);
  });
  const joints = [];
  function joint(name) {
    const bone = bones.get(name);
    const entry = { bone, base: bone.quaternion.clone() };
    joints.push(entry);
    return entry;
  }
  const knee = joint('ひざ.L');
  const ankle = joint('足首.L');
  const elbow = joint('ひじ.L');
  const wrist = joint('手首.L');
  const chest = joint('上半身');
  const upperChest = joint('上半身2');
  const head = joint('頭');
  const angles = new Euler();
  const delta = new Quaternion();

  function rotate({ bone, base }, scale, x, y = 0, z = 0) {
    angles.set(x * scale, y * scale, z * scale, 'YXZ');
    bone.quaternion.multiplyQuaternions(base, delta.setFromEuler(angles));
  }

  return {
    restore() {
      for (const { bone, base } of joints) bone.quaternion.copy(base);
    },
    capture() {
      for (const { bone, base } of joints) base.copy(bone.quaternion);
    },
    update(t, remaining) {
      const scale = smoothstep(1 - remaining / 0.45) * Math.PI / 180;
      if (!scale) return;
      const cycle = t % 9;
      const burst = smoothstep(cycle / 0.65) * (1 - smoothstep((cycle - 3.6) / 0.85));
      const swing = Math.sin(t * 2.2) * 0.45 + Math.sin(t * 5.6) * burst;
      const lag = Math.sin(t * 2.2 - 0.45) * 0.45 + Math.sin(t * 5.6 - 0.35) * burst;
      rotate(knee, scale, 2.2 * swing);
      rotate(ankle, scale, 5.2 * lag, 0, 0.9 * swing);
      rotate(elbow, scale, 1.8 * Math.sin(t * 0.88 + 0.7), 0, 3.4 * Math.sin(t * 1.35));
      rotate(wrist, scale, 10.5 * Math.sin(t * 1.65 - 0.35), 0, 4.2 * Math.sin(t * 1.05 + 0.4));
      rotate(chest, scale, 0.55 * Math.sin(t * 1.55));
      rotate(upperChest, scale, 0.50 * Math.sin(t * 1.55 - 0.25));
      rotate(head, scale, 0.9 * Math.sin(t * 0.73), 0.7 * Math.sin(t * 0.57), 1.6 * Math.sin(t * 0.41));
    },
  };
}

function sampleSeat(rig, time) {
  rig.idle.restore();
  rig.action.time = time;
  rig.mixer.update(0);
  rig.idle.capture();
  // The classroom exporter stores cloth shape-key weights in a helper node's translation.
  const { x, y } = rig.clothWeights.position;
  for (const { influences, fitX, fitY } of rig.morphs) {
    if (fitX !== undefined) influences[fitX] = x;
    if (fitY !== undefined) influences[fitY] = y;
  }
  for (const prop of rig.lollipop) prop.visible = time >= rig.duration;
}

function configureSeat(asset) {
  const rig = configureRig(asset, true);
  // The classroom rig faces +Z, opposite the standing VRM.
  rig.model.rotation.y = Math.PI;
  rig.mixer = new AnimationMixer(rig.model);
  const clip = asset.animations.find(({ name }) => name === 'classroom_transition');
  rig.action = rig.mixer.clipAction(clip).play();
  rig.action.paused = true;
  rig.duration = clip.duration;
  rig.idle = createSeatIdle(rig.model);
  rig.clothWeights = rig.model.getObjectByName('Ellen_Morph_Weights');
  rig.lollipop = ['White_lollipop_stick', 'Cherry_lollipop'].map((name) => rig.model.getObjectByName(name));

  // Frame the whole path and chair with a fixed view so sitting doesn't look like a camera zoom.
  const bounds = new Box3();
  for (let i = 0; i <= 6; i++) {
    sampleSeat(rig, rig.duration * i / 6);
    bounds.union(computeBounds(rig.model));
  }
  rig.fit = bounds;
  sampleSeat(rig, 0);
  rig.model.visible = false;
  return rig;
}

function setSeatTime(time) {
  const { seat, standing } = outfit;
  const visible = time > 0;
  const changed = seat.model.visible !== visible;
  seatTime = time;
  seat.model.visible = visible;
  standing.model.visible = !visible;
  if (visible) sampleSeat(seat, time);
  if (changed) {
    springInitialized = false;
    applyCameraFraming();
  }
}

function applyHelmet() {
  outfit.standing.helmet.visible = requestedHelmet;
  outfit.seat.helmet.visible = requestedHelmet;
  outfit.shading.setHelmet(requestedHelmet);
  applyCameraFraming();
}

function advancePose(delta, resetSprings) {
  idleTime += delta;
  // A drag temporarily uses the standing rig. The selected seat pose returns after release.
  if (!held && pickupWeight <= 1e-4 && (requestedSeat || seatTime > 0)) {
    const { duration } = outfit.seat;
    const time = requestedSeat ? Math.min(duration, seatTime + delta) : Math.max(0, seatTime - delta);
    if (time !== seatTime) setSeatTime(time);
    if (seatTime > 0) {
      outfit.seat.idle.update(idleTime, duration - seatTime);
      return;
    }
  }

  const { model } = outfit.standing;
  springBones.resetToRest();
  updateActionWeights(idleTime);
  mixer.update(delta);
  model.updateMatrixWorld(true);
  springBones.step(resetSprings ? 0 : delta, pickupWeight, resetSprings);
}

function stepSimulation(elapsed) {
  if (!springInitialized || elapsed > 0.25) {
    springInitialized = true;
    springAccumulator = 0;
    advancePose(elapsed, true);
    return;
  }

  springAccumulator += elapsed;
  let stepped = false;
  while (springAccumulator >= springStep) {
    springAccumulator -= springStep;
    advancePose(springStep, false);
    stepped = true;
  }
  if (!stepped && springAccumulator > 0) {
    const dt = springAccumulator;
    springAccumulator = 0;
    advancePose(dt, false);
  }
}

function render() {
  scene.updateMatrixWorld();
  activeRig().updateHead(camera);
  renderer.render(scene, camera);
}

function syncAnimation() {
  if (!mixer || nativePaused || document.hidden) {
    cancelAnimationFrame(frameRequest);
    frameRequest = 0;
    lastFrame = undefined;
    return;
  }
  if (frameRequest === 0) frameRequest = requestAnimationFrame(tick);
}

function tick(now) {
  if (lastFrame === undefined || now + 1 >= nextFrameAt) {
    const observer = frameObserver;
    const frameStartedMs = observer ? performance.now() : 0;
    const elapsed = lastFrame === undefined ? 0 : Math.min((now - lastFrame) / 1000, 0.1);
    if (lastFrame === undefined || now - nextFrameAt > frameInterval) nextFrameAt = now;

    lastFrame = now;
    nextFrameAt += frameInterval;
    stepSimulation(elapsed);

    const blinkPhase = idleTime % 4.6;
    const blink = Math.max(0, 1 - Math.abs(blinkPhase - 4.4) / 0.11);

    const targetMouth = [0, 0, 0, 0, 0];
    if (lipSyncClip) {
      const frameIndex = Math.floor(((now - lipSyncStartMs) / 1000) * (lipSyncData.fps || 30));
      const base = frameIndex * 5;
      if (base >= 0 && base + 4 < lipSyncClip.length) {
        for (let i = 0; i < 5; i++) targetMouth[i] = lipSyncClip[base + i] / 255;
      } else if (base >= lipSyncClip.length) {
        lipSyncClip = null;
      }
    }
    const mouthLerp = Math.min(1, elapsed * 24);
    for (let i = 0; i < 5; i++) {
      currentMouth[i] += (targetMouth[i] - currentMouth[i]) * mouthLerp;
      if (currentMouth[i] < 0.002) currentMouth[i] = 0;
    }
    const upper = requestedHelmet ? 1 - 0.70 * blink : 0;
    const mouth = requestedHelmet ? Math.max(0, 1 - Math.max(...currentMouth) * 2.5) : 0;
    for (const { influences, blink: blinkIndex, vowels, helmetUpper, helmetMouth } of activeRig().morphs) {
      if (blinkIndex !== undefined) influences[blinkIndex] = blink;
      if (helmetUpper !== undefined) influences[helmetUpper] = upper;
      if (helmetMouth !== undefined) influences[helmetMouth] = mouth;
      for (let i = 0; i < 5; i++) {
        if (vowels[i] !== undefined) influences[vowels[i]] = currentMouth[i];
      }
    }

    beforeRenderHook?.();
    render();
    if (firstFrameMs === null) firstFrameMs = performance.now();
    observer?.(now, performance.now() - frameStartedMs);
  }
  frameRequest = requestAnimationFrame(tick);
}

function releaseModel(model) {
  model.removeFromParent();
  const resources = new Set();
  model.traverse((mesh) => {
    if (!mesh.isMesh) return;
    resources.add(mesh.geometry);
    resources.add(mesh.material);
    if (mesh.material.map) resources.add(mesh.material.map);
    if (mesh.isSkinnedMesh) resources.add(mesh.skeleton);
  });
  for (const resource of resources) resource.dispose();
}

function showOutfit(maid, asset, seatAsset, shading) {
  if (outfit) {
    outfit.shading.dispose();
    for (const rig of [outfit.standing, outfit.seat]) {
      // Both helmet clones share the accessory asset.
      rig.helmet.removeFromParent();
      releaseModel(rig.model);
    }
  }

  const standing = configureRig(asset, false);
  springBones = createSpringBones(standing.model, asset.parser.json.extras?.vrmSpringBones);
  const clips = new Map(asset.animations.map((clip) => [clip.name, clip]));
  mixer = new AnimationMixer(standing.model);
  idleActions = idleClipNames.map((name, i) =>
    mixer.clipAction(clips.get(name)).setEffectiveWeight(i === 0 ? 1 : 0).play());
  dragAction = mixer.clipAction(clips.get('drag')).setEffectiveWeight(0).play();
  activeIdleSlot = 0;
  manualBlendFromSlot = -1;
  mixer.update(0);
  fitStandingRig(standing);

  const seat = configureSeat(seatAsset);
  outfit = { maid, standing, seat, shading };
  scene.add(standing.model, seat.model);
  standing.updateHead = shading.apply(standing.model);
  seat.updateHead = shading.apply(seat.model);
  shading.setEnhanced(enhancedRendering);
  applyHelmet();
  if (seatTime > 0) setSeatTime(Math.min(seatTime, seat.duration));

  springAccumulator = 0;
  springInitialized = !seat.model.visible;
  if (springInitialized) {
    advancePose(0, true);
    // Start with the tail and skirt settled in the current standing pose.
    for (let i = 0; i < 18; i++) {
      springBones.resetToRest();
      mixer.update(0);
      standing.model.updateMatrixWorld(true);
      springBones.step(springStep, pickupWeight, false);
    }
  }
  resize();
  syncAnimation();
}

async function refreshOutfit() {
  if (loadingOutfit) return;
  loadingOutfit = true;
  try {
    while (outfit?.maid !== requestedMaid) {
      const maid = requestedMaid;
      const name = maid ? 'Maid' : 'School';
      const [asset, seatAsset, shading] = await Promise.all([
        loader.loadAsync(name + '.glb'),
        loader.loadAsync(name + '-Seated.glb'),
        loadOutfitShading(maid),
      ]);
      if (maid === requestedMaid) {
        showOutfit(maid, asset, seatAsset, shading);
      } else {
        shading.dispose();
        releaseModel(asset.scene);
        releaseModel(seatAsset.scene);
      }
    }
  } finally {
    loadingOutfit = false;
  }
}

async function start() {
  renderer = new WebGLRenderer({ canvas, alpha: true, antialias: true });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 3));
  renderer.setClearColor(0, 0);

  const [helmet, lipSync] = await Promise.all([
    loader.loadAsync('watermelon_helmet.glb'),
    fetch('voices/lipsync.json').then((res) => (res.ok ? res.json() : null)).catch(() => null),
  ]);
  helmetAsset = helmet;
  if (lipSync?.clips) lipSyncData = lipSync;
  await refreshOutfit();
}

function showLoadError(error) {
  console.error('Could not load the Ellen renderer.', error);
  const status = document.querySelector('#error');
  status.textContent = 'Ellen could not load.';
  status.hidden = false;
}

start().catch(showLoadError);
