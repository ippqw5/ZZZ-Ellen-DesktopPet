import { Matrix3, Matrix4, PropertyBinding, Quaternion, Vector3 } from 'three';

const RELEASE_SECONDS = 0.15;
const IDENTITY = new Matrix4();

const _v0 = new Vector3();
const _v1 = new Vector3();
const _v2 = new Vector3();
const _origin = new Vector3();
const _restDir = new Vector3();
const _restTip = new Vector3();
const _previous = new Vector3();
const _current = new Vector3();
const _proposed = new Vector3();
const _dir = new Vector3();
const _next = new Vector3();
const _gravity = new Vector3();
const _offset = new Vector3();
const _axis = new Vector3();
const _fallback = new Vector3();
const _tangent = new Vector3();
const _tmpPos = new Vector3();
const _tmpScale = new Vector3();
const _base = new Matrix4();
const _invCenter = new Matrix4();
const _normalMat = new Matrix3();
const _parentQuat = new Quaternion();
const _baseQuat = new Quaternion();
const _deltaQuat = new Quaternion();
const _newWorldQuat = new Quaternion();

function maxScale(matrix) {
  const e = matrix.elements;
  const sx = Math.hypot(e[0], e[1], e[2]);
  const sy = Math.hypot(e[4], e[5], e[6]);
  const sz = Math.hypot(e[8], e[9], e[10]);
  return Math.max(sx, sy, sz);
}

function orthogonal(vec, out) {
  if (Math.abs(vec.x) < 0.9) {
    out.set(0, -vec.z, vec.y);
  } else {
    out.set(-vec.z, 0, vec.x);
  }
  return out.normalize();
}

function directionOr(vec, fallback, out) {
  const len = vec.length();
  if (len > 1e-7) {
    return out.copy(vec).divideScalar(len);
  }
  return out.copy(fallback);
}

function rotationBetween(start, end, out) {
  const alignment = start.dot(end);
  if (alignment < -0.99999) {
    orthogonal(start, _v0);
    return out.setFromAxisAngle(_v0, Math.PI);
  }
  _v0.crossVectors(start, end);
  out.set(_v0.x, _v0.y, _v0.z, 1 + alignment).normalize();
  return out;
}

function separate(origin, boneLength, center, radius, preferred, direction) {
  _offset.subVectors(center, origin);
  const distance = _offset.length();
  if (distance < 1e-7) return false;
  _axis.copy(_offset).divideScalar(distance);

  const maximum = (distance * distance + boneLength * boneLength - radius * radius) /
    (2 * distance * boneLength);
  const alignment = direction.dot(_axis);
  if (alignment <= maximum + 1e-6) return false;
  if (maximum <= -1) {
    const changed = alignment > -0.99999;
    direction.copy(_axis).negate();
    return changed;
  }

  _v1.copy(preferred).addScaledVector(_axis, -preferred.dot(_axis));
  orthogonal(_axis, _v2);
  directionOr(_v1, _v2, _fallback);

  _v1.copy(direction).addScaledVector(_axis, -alignment);
  directionOr(_v1, _fallback, _tangent);

  _v1.copy(_axis).multiplyScalar(maximum)
    .addScaledVector(_tangent, Math.sqrt(Math.max(0, 1 - maximum * maximum)));
  _v2.copy(_axis).negate();
  directionOr(_v1, _v2, direction);
  return true;
}

export function createSpringBones(model, spec) {
  if (!spec || !spec.boneGroups?.length) {
    return {
      resetToRest() {},
      step() {},
    };
  }

  model.updateMatrixWorld(true);
  const nodeByName = new Map();
  model.traverse((object) => {
    if (object.name && !nodeByName.has(object.name)) {
      nodeByName.set(object.name, object);
    }
  });
  const resolveNode = (name) => {
    if (!name) return null;
    return nodeByName.get(name)
      ?? nodeByName.get(PropertyBinding.sanitizeNodeName(name))
      ?? null;
  };

  const colliders = [];
  const offsets = [0];
  for (const group of spec.colliderGroups ?? []) {
    const node = resolveNode(group.node);
    if (node) {
      for (const collider of group.colliders ?? []) {
        colliders.push({
          node,
          offset: new Vector3(...collider.offset),
          radius: collider.radius,
        });
      }
    } else {
      console.warn('Missing VRM spring collider node:', group.node);
    }
    offsets.push(colliders.length);
  }
  const worldSpheres = colliders.map(() => ({ position: new Vector3(), radius: 0 }));

  const assigned = new Set();
  const groups = [];
  const allJoints = [];

  for (const def of spec.boneGroups) {
    const center = resolveNode(def.center);
    const groupColliders = [];
    for (const idx of def.colliderGroups ?? []) {
      const start = offsets[idx] ?? 0;
      const end = offsets[idx + 1] ?? start;
      for (let i = start; i < end; i++) groupColliders.push(i);
    }

    const joints = [];
    const addJoint = (bone) => {
      if (!bone || assigned.has(bone)) return;
      assigned.add(bone);

      const bonePos = new Vector3().setFromMatrixPosition(bone.matrixWorld);
      const segment = new Vector3();
      if (bone.children.length > 0) {
        const childPos = new Vector3().setFromMatrixPosition(bone.children[0].matrixWorld);
        segment.subVectors(childPos, bonePos);
      } else {
        const fallbackDown = new Vector3(0, -1, 0);
        if (bone.parent) {
          const parentPos = new Vector3().setFromMatrixPosition(bone.parent.matrixWorld);
          directionOr(_v0.subVectors(bonePos, parentPos), fallbackDown, segment);
        } else {
          segment.copy(fallbackDown);
        }
        segment.multiplyScalar(0.07 * maxScale(bone.matrixWorld));
      }

      const boneLength = segment.length();
      if (boneLength <= 1e-7) return;

      const invWorld = bone.matrixWorld.clone().invert();
      const invNormal = new Matrix3().setFromMatrix4(invWorld);
      const localTip = segment.clone().applyMatrix3(invNormal);

      const joint = {
        node: bone,
        restPosition: bone.position.clone(),
        restQuaternion: bone.quaternion.clone(),
        restScale: bone.scale.clone(),
        localTip,
        length: boneLength,
        previous: new Vector3(),
        current: new Vector3(),
      };
      joints.push(joint);
      allJoints.push(joint);

      for (const child of bone.children) {
        addJoint(child);
      }
    };

    for (const boneName of def.bones ?? []) {
      addJoint(resolveNode(boneName));
    }
    if (joints.length === 0) continue;

    groups.push({
      center,
      gravity: new Vector3(...def.gravity),
      stiffness: def.stiffness,
      drag: def.drag,
      radius: def.radius,
      extraSkirtMargin: (def.comment ?? '').startsWith('Skirt_'),
      colliders: groupColliders,
      joints,
    });
  }

  const pickupMargin = spec.pickupMargin ?? 0.02;
  let skirtMargin = 0;

  return {
    resetToRest() {
      for (const joint of allJoints) {
        joint.node.position.copy(joint.restPosition);
        joint.node.quaternion.copy(joint.restQuaternion);
        joint.node.scale.copy(joint.restScale);
      }
    },

    step(delta, pickupWeight, reset) {
      const marginTarget = pickupMargin * pickupWeight;
      skirtMargin = reset
        ? marginTarget
        : Math.max(marginTarget, skirtMargin - (pickupMargin * delta) / RELEASE_SECONDS);

      for (let i = 0; i < colliders.length; i++) {
        const source = colliders[i];
        const sphere = worldSpheres[i];
        sphere.position.copy(source.offset).applyMatrix4(source.node.matrixWorld);
        sphere.radius = source.radius * maxScale(source.node.matrixWorld);
      }

      _normalMat.setFromMatrix4(model.matrixWorld);

      for (const group of groups) {
        const centerMat = group.center ? group.center.matrixWorld : IDENTITY;
        _invCenter.copy(centerMat).invert();
        _gravity.copy(group.gravity).applyMatrix3(_normalMat);

        for (const joint of group.joints) {
          const bone = joint.node;
          const parentMat = bone.parent ? bone.parent.matrixWorld : model.matrixWorld;
          bone.updateMatrix();
          _base.multiplyMatrices(parentMat, bone.matrix);
          _origin.setFromMatrixPosition(_base);
          _restDir.copy(joint.localTip).transformDirection(_base);
          _restTip.copy(_origin).addScaledVector(_restDir, joint.length);

          if (reset) {
            _previous.copy(_restTip);
            _current.copy(_restTip);
          } else {
            _previous.copy(joint.previous).applyMatrix4(centerMat);
            _current.copy(joint.current).applyMatrix4(centerMat);
          }

          _proposed.copy(_current)
            .addScaledVector(_v0.subVectors(_current, _previous), 1 - group.drag)
            .addScaledVector(_restDir, group.stiffness * delta)
            .addScaledVector(_gravity, delta);

          directionOr(_v0.subVectors(_proposed, _origin), _restDir, _dir);

          const margin = group.extraSkirtMargin ? skirtMargin : 0;
          const radius = (group.radius + margin) * maxScale(_base);
          for (let pass = 0; pass < 3; pass++) {
            let moved = false;
            for (const colliderIdx of group.colliders) {
              const sphere = worldSpheres[colliderIdx];
              if (separate(_origin, joint.length, sphere.position, radius + sphere.radius, _restDir, _dir)) {
                moved = true;
              }
            }
            if (!moved) break;
          }

          _next.copy(_origin).addScaledVector(_dir, joint.length);
          joint.previous.copy(_current).applyMatrix4(_invCenter);
          joint.current.copy(_next).applyMatrix4(_invCenter);

          rotationBetween(_restDir, _dir, _deltaQuat);
          parentMat.decompose(_tmpPos, _parentQuat, _tmpScale);
          _base.decompose(_tmpPos, _baseQuat, _tmpScale);
          _newWorldQuat.multiplyQuaternions(_deltaQuat, _baseQuat);
          bone.quaternion.copy(_parentQuat).invert().multiply(_newWorldQuat).normalize();
          bone.updateMatrix();
          bone.matrixWorld.multiplyMatrices(parentMat, bone.matrix);
        }
      }
    },
  };
}
