import {
  AnimationMixer,
  Box3,
  OrthographicCamera,
  Scene,
  Vector3,
  WebGLRenderer,
} from 'three';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import { loadSchoolShading } from './school-shading.js';
import { createSpringBones } from './spring-bones.js';

const frameInterval = 1000 / 30;
const springStep = 1 / 60;
const idleSlotSeconds = 30;
const idleBlendSeconds = 1;
const pickupTransition = 0.28;
const idleClipNames = ['campus', 'relaxed', 'thinking', 'curious'];
const vowelMorphNames = ['あ', 'い', 'う', 'え', 'お'];
const canvas = document.querySelector('canvas');
const camera = new OrthographicCamera(-1, 1, 1, -1, 0.1, 10);
const scene = new Scene();
const blinkMeshes = [];
const mouthMeshes = [];

let renderer;
let avatar;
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
let shading;
let lipSyncData = { fps: 30, clips: {} };
let lipSyncClip = null;
let lipSyncStartMs = 0;
const currentMouth = [0, 0, 0, 0, 0];
let idleCameraPos;
let dragCameraPos;
let idleCameraBounds;
let dragCameraBounds;
let appliedPickupWeight = -1;
let frameRequest = 0;
let frameObserver = null;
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
  setFrameObserver(observer) {
    frameObserver = observer;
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
    if (shading) {
      shading.setEnhanced(enhancedRendering);
      if (renderer && avatar) render();
    }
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

function applyCameraFraming() {
  if (!idleCameraBounds || !dragCameraBounds) return;
  const width = canvas.clientWidth;
  const height = canvas.clientHeight;
  if (width === 0 || height === 0) return;

  const w = pickupWeight;
  camera.position.lerpVectors(idleCameraPos, dragCameraPos, w);
  camera.updateMatrixWorld();

  const boundsX = idleCameraBounds.x + (dragCameraBounds.x - idleCameraBounds.x) * w;
  const boundsY = idleCameraBounds.y + (dragCameraBounds.y - idleCameraBounds.y) * w;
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
  if (!idleCameraBounds) return;

  const width = canvas.clientWidth;
  const height = canvas.clientHeight;
  if (width === 0 || height === 0) return;

  applyCameraFraming();
  renderer.setSize(width, height, false);
  renderer.getDrawingBufferSize(shading.viewport);
  render();
}

function configureAvatar(model) {
  model.traverse((object) => {
    if (!object.isSkinnedMesh) return;

    // The skin and its tail move outside the bind-pose bounds during the idle.
    object.frustumCulled = false;

    const blinkIndex = object.morphTargetDictionary?.['まばたき'];
    if (blinkIndex !== undefined) {
      blinkMeshes.push({ influences: object.morphTargetInfluences, blinkIndex });
    }
    const vowelIndices = vowelMorphNames.map((name) => object.morphTargetDictionary?.[name]);
    if (vowelIndices.some((idx) => idx !== undefined)) {
      mouthMeshes.push({ influences: object.morphTargetInfluences, vowelIndices });
    }
  });
}

function computeSkinnedBounds(model) {
  model.updateMatrixWorld(true);
  const box = new Box3();
  model.traverse((object) => {
    if (!object.isSkinnedMesh) return;
    object.computeBoundingBox();
    if (object.boundingBox) {
      box.union(object.boundingBox.clone().applyMatrix4(object.matrixWorld));
    }
  });
  return box.isEmpty() ? new Box3().setFromObject(model) : box;
}

function fitCameraPose(model, basePosition) {
  camera.position.copy(basePosition);
  camera.updateMatrixWorld();
  const bounds = computeSkinnedBounds(model);
  bounds.applyMatrix4(camera.matrixWorldInverse);
  const frameCenter = bounds.getCenter(new Vector3());
  camera.translateX(frameCenter.x);
  camera.translateY(frameCenter.y);
  camera.updateMatrixWorld();
  return {
    position: camera.position.clone(),
    bounds: bounds.getSize(new Vector3()),
  };
}

function fitCamera(model) {
  const initialBounds = computeSkinnedBounds(model);
  const center = initialBounds.getCenter(new Vector3());
  // The standing VRM faces -Z. A slight turn gives the tail some depth.
  const basePosition = center.clone().add(new Vector3(0.50, 0.22, -4));
  camera.position.copy(basePosition);
  camera.lookAt(center);
  camera.updateMatrixWorld();

  const idleFit = fitCameraPose(model, basePosition);
  idleCameraPos = idleFit.position;
  idleCameraBounds = idleFit.bounds;

  // Sample the lifted pose so the raised tail stays unclipped during drags.
  for (const action of idleActions) action.setEffectiveWeight(0);
  dragAction.setEffectiveWeight(1);
  mixer.update(0.35);
  const dragFit = fitCameraPose(model, basePosition);
  dragCameraPos = dragFit.position;
  dragCameraBounds = dragFit.bounds;
  // Slightly pad drag vertical bounds for tail swing.
  dragCameraBounds.y *= 1.06;

  dragAction.reset().setEffectiveWeight(0).play();
  for (let i = 0; i < idleActions.length; i++) {
    idleActions[i].reset().setEffectiveWeight(i === 0 ? 1 : 0).play();
  }
  activeIdleSlot = 0;
  mixer.update(0);
  camera.position.copy(idleCameraPos);
  camera.updateMatrixWorld();
}

function advancePose(delta, resetSprings) {
  idleTime += delta;
  springBones.resetToRest();
  updateActionWeights(idleTime);
  mixer.update(delta);
  avatar.updateMatrixWorld(true);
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
  shading.updateHead(camera);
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
    for (const { influences, blinkIndex } of blinkMeshes) influences[blinkIndex] = blink;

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
    for (const { influences, vowelIndices } of mouthMeshes) {
      for (let i = 0; i < 5; i++) {
        if (vowelIndices[i] !== undefined) influences[vowelIndices[i]] = currentMouth[i];
      }
    }

    render();
    if (firstFrameMs === null) firstFrameMs = performance.now();
    observer?.(now, performance.now() - frameStartedMs);
  }
  frameRequest = requestAnimationFrame(tick);
}

async function start() {
  renderer = new WebGLRenderer({ canvas, alpha: true, antialias: true });
  renderer.setPixelRatio(Math.min(window.devicePixelRatio, 3));
  renderer.setClearColor(0, 0);

  const [asset, schoolShading, lipSync] = await Promise.all([
    new GLTFLoader().loadAsync('School.glb'),
    loadSchoolShading(),
    fetch('voices/lipsync.json').then((res) => (res.ok ? res.json() : null)).catch(() => null),
  ]);
  shading = schoolShading;
  if (lipSync && lipSync.clips) lipSyncData = lipSync;
  const clipsByName = new Map(asset.animations.map((clip) => [clip.name, clip]));
  const idleClips = idleClipNames.map((name) => {
    const clip = clipsByName.get(name);
    if (!clip) throw new Error('The ' + name + ' idle is missing from School.glb.');
    return clip;
  });
  const drag = clipsByName.get('drag');
  if (!drag) throw new Error('The drag animation is missing from School.glb.');

  avatar = asset.scene;
  configureAvatar(avatar);
  scene.add(avatar);

  // Capture VRM spring bone rest transforms before playing animations.
  const springSpec = asset.userData?.vrmSpringBones
    ?? avatar.userData?.vrmSpringBones
    ?? asset.parser?.json?.extras?.vrmSpringBones;
  springBones = createSpringBones(avatar, springSpec);

  mixer = new AnimationMixer(avatar);
  idleActions = idleClips.map((clip, index) => {
    const action = mixer.clipAction(clip);
    action.setEffectiveWeight(index === 0 ? 1 : 0).play();
    return action;
  });
  dragAction = mixer.clipAction(drag);
  dragAction.setEffectiveWeight(0).play();
  activeIdleSlot = 0;
  mixer.update(0);

  fitCamera(avatar);
  // Settle spring bones on the opening pose so skirt and tail start naturally draped.
  advancePose(0, true);
  for (let i = 0; i < 18; i++) {
    springBones.resetToRest();
    mixer.update(0);
    avatar.updateMatrixWorld(true);
    springBones.step(springStep, 0, false);
  }
  springInitialized = true;

  shading.apply(avatar);
  shading.setEnhanced(enhancedRendering);
  resize();
  syncAnimation();
}

start().catch((error) => {
  console.error('Could not start the Ellen renderer.', error);
  const status = document.querySelector('#error');
  status.textContent = 'Ellen could not load.';
  status.hidden = false;
});
