#include "spring_bones.h"

#include <tiny_gltf.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <stdexcept>

namespace zzz {
namespace {
using namespace DirectX;
constexpr float releaseSeconds = .15f;

float length(FXMVECTOR direction) { return XMVectorGetX(XMVector3Length(direction)); }
float dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

XMVECTOR directionOr(FXMVECTOR direction, FXMVECTOR fallback)
{
    const auto size = length(direction);
    return size > 1e-7f ? direction / size : fallback;
}

float maxScale(FXMMATRIX matrix)
{
    return std::max({length(matrix.r[0]), length(matrix.r[1]), length(matrix.r[2])});
}

XMVECTOR unityDirection(const tinygltf::Value& value)
{
    return XMVectorSet(float(value.Get("x").GetNumberAsDouble()), float(value.Get("y").GetNumberAsDouble()),
        -float(value.Get("z").GetNumberAsDouble()), 0);
}

XMMATRIX rotationBetween(FXMVECTOR start, FXMVECTOR end)
{
    const auto alignment = dot(start, end);
    const auto quaternion = alignment < -.99999f
        ? XMQuaternionRotationAxis(XMVector3Orthogonal(start), XM_PI)
        : XMQuaternionNormalize(XMVectorSetW(XMVector3Cross(start, end), 1.f + alignment));
    return XMMatrixRotationQuaternion(quaternion);
}

bool separate(FXMVECTOR origin, float length, FXMVECTOR center, float radius,
    FXMVECTOR preferred, XMVECTOR& direction)
{
    const auto offset = center - origin;
    const float distance = XMVectorGetX(XMVector3Length(offset));
    if (distance < 1e-7f) return false;
    const auto axis = offset / distance;
    // The endpoint stays on its bone-length sphere. The collider's intersection
    // with that sphere defines the last allowed direction toward its center.
    const auto maximum = (distance * distance + length * length - radius * radius) /
        (2.f * distance * length);
    const auto alignment = dot(direction, axis);
    if (alignment <= maximum + 1e-6f) return false;
    if (maximum <= -1.f) {
        const bool changed = alignment > -.99999f;
        direction = -axis;
        return changed;
    }
    const auto fallback = directionOr(preferred - axis * dot(preferred, axis), XMVector3Normalize(XMVector3Orthogonal(axis)));
    const auto tangent = directionOr(direction - axis * alignment, fallback);
    direction = directionOr(axis * maximum + tangent * std::sqrt(std::max(0.f, 1.f - maximum * maximum)), -axis);
    return true;
}
}

void SpringBones::load(const tinygltf::Model& model, std::span<const XMMATRIX> restWorld, const OutfitSpec& outfit)
{
    pickupMargin_ = outfit.springPickupMargin;
    const auto extension = model.extensions.find("VRM");
    if (extension == model.extensions.end() || !extension->second.Has("secondaryAnimation"))
        throw std::runtime_error("The standing VRM is missing secondary animation");
    const auto& springs = extension->second.Get("secondaryAnimation");
    std::vector<int> parents(model.nodes.size(), -1);
    for (std::size_t node = 0; node < model.nodes.size(); ++node)
        for (const auto child : model.nodes[node].children) parents.at(child) = int(node);

    std::vector<std::size_t> offsets{0};
    for (const auto& group : springs.Get("colliderGroups").Get<tinygltf::Value::Array>()) {
        const auto node = group.Get("node").GetNumberAsInt();
        if (node < 0 || std::size_t(node) >= model.nodes.size())
            throw std::runtime_error("VRM spring collider node is out of range");
        for (const auto& collider : group.Get("colliders").Get<tinygltf::Value::Array>())
            colliders_.push_back({node, unityDirection(collider.Get("offset")), float(collider.Get("radius").GetNumberAsDouble())});
        offsets.push_back(colliders_.size());
    }
    worldSpheres_.resize(colliders_.size());

    std::vector<bool> assigned(model.nodes.size(), false);
    for (const auto& definition : springs.Get("boneGroups").Get<tinygltf::Value::Array>()) {
        Group group{};
        group.center = definition.Get("center").GetNumberAsInt();
        if (group.center < -1 || (group.center >= 0 && std::size_t(group.center) >= model.nodes.size()))
            throw std::runtime_error("VRM spring center is out of range");
        group.gravity = unityDirection(definition.Get("gravityDir")) * float(definition.Get("gravityPower").GetNumberAsDouble());
        group.stiffness = float(definition.Get("stiffiness").GetNumberAsDouble());
        group.drag = float(definition.Get("dragForce").GetNumberAsDouble());
        group.radius = float(definition.Get("hitRadius").GetNumberAsDouble());
        const auto name = definition.Get("comment").Get<std::string>();
        group.extraSkirtMargin = name.starts_with("Skirt_");
        for (const auto& rule : outfit.rearSkirtWeights) {
            if (name == rule.groupName) {
                group.rearSkirtWeight = rule.weight;
                break;
            }
        }
        for (const auto& index : definition.Get("colliderGroups").Get<tinygltf::Value::Array>()) {
            const auto first = std::size_t(index.GetNumberAsInt());
            for (auto i = offsets.at(first); i < offsets.at(first + 1); ++i) group.colliders.push_back(i);
        }
        const auto addJoint = [&](auto&& add, int index) -> void {
            const auto& bone = model.nodes.at(index);
            const auto parent = parents.at(index);
            if (assigned.at(index)) throw std::runtime_error("VRM spring chains overlap");
            assigned[index] = true;
            const auto& transform = restWorld[index];
            XMVECTOR segment;
            if (!bone.children.empty()) {
                segment = restWorld[bone.children.front()].r[3] - transform.r[3];
            } else {
                const auto axis = parent < 0 ? XMVectorSet(0, -1, 0, 0) :
                    directionOr(transform.r[3] - restWorld[parent].r[3], XMVectorSet(0, -1, 0, 0));
                segment = axis * (.07f * maxScale(transform));
            }
            const auto boneLength = length(segment);
            if (boneLength <= 1e-7f) throw std::runtime_error("VRM has a spring joint with no length");
            const auto tip = XMVector3TransformNormal(segment, XMMatrixInverse(nullptr, transform));
            group.joints.push_back({index, parent, tip, XMVectorZero(), XMVectorZero(), boneLength});
            for (const auto child : bone.children) add(add, child);
        };
        for (const auto& root : definition.Get("bones").Get<tinygltf::Value::Array>()) addJoint(addJoint, root.GetNumberAsInt());
        if (group.joints.empty()) continue;
        if (group.rearSkirtWeight > 0) {
            const auto& joint = group.joints.front();
            const auto localRoot = XMVector3TransformCoord(restWorld[joint.node].r[3],
                XMMatrixInverse(nullptr, restWorld[joint.parent]));
            group.rearSkirtRadial = XMVector3Normalize(XMVectorSetY(localRoot, 0.f));
        }
        groups_.push_back(std::move(group));
    }
}

void SpringBones::step(std::span<const XMMATRIX> local, std::span<XMMATRIX> world, const XMMATRIX& root,
    float delta, float pickupWeight, bool reset)
{
    const float marginTarget = pickupMargin_ * pickupWeight;
    skirtMargin_ = reset ? marginTarget : std::max(marginTarget, skirtMargin_ - pickupMargin_ * delta / releaseSeconds);
    contacts_ = 0;
    for (std::size_t i = 0; i < colliders_.size(); ++i) {
        const auto& source = colliders_[i];
        const auto& transform = world[source.node];
        worldSpheres_[i] = {XMVector3TransformCoord(source.offset, transform), source.radius * maxScale(transform)};
    }
    for (auto& group : groups_) {
        const auto center = group.center < 0 ? XMMatrixIdentity() : world[group.center];
        const auto inverseCenter = XMMatrixInverse(nullptr, center);
        const auto gravity = XMVector3TransformNormal(group.gravity, root);
        const auto skirtGuide = group.rearSkirtWeight * pickupWeight;
        auto outward = XMVectorZero();
        if (skirtGuide > 0) {
            const auto side = directionOr(XMVectorSetY(world[group.joints.front().parent].r[0], 0.f),
                XMVectorSet(-1, 0, 0, 0));
            const auto back = XMVector3Cross(side, XMVectorSet(0, 1, 0, 0));
            outward = side * XMVectorGetX(group.rearSkirtRadial) + back * XMVectorGetZ(group.rearSkirtRadial);
        }
        for (std::size_t index = 0; index < group.joints.size(); ++index) {
            auto& joint = group.joints[index];
            const auto parent = joint.parent < 0 ? root : world[joint.parent];
            const auto base = local[joint.node] * parent;
            const auto origin = base.r[3];
            const auto restDirection = XMVector3Normalize(XMVector3TransformNormal(joint.localTip, base));
            const auto restTip = origin + restDirection * joint.length;
            const auto previous = reset ? restTip : XMVector3TransformCoord(joint.previous, center);
            const auto current = reset ? restTip : XMVector3TransformCoord(joint.current, center);
            const auto proposed = current + (current - previous) * (1.f - group.drag) +
                (restDirection * group.stiffness + gravity) * delta;
            auto direction = directionOr(proposed - origin, restDirection);
            const auto margin = group.extraSkirtMargin ? skirtMargin_ : 0.f;
            const auto radius = (group.radius + margin) * maxScale(base);
            for (int pass = 0; pass < 3; ++pass) {
                bool moved = false;
                for (const auto collider : group.colliders) {
                    const auto& sphere = worldSpheres_[collider];
                    if (separate(origin, joint.length, sphere.position, radius + sphere.radius, restDirection, direction)) {
                        ++contacts_;
                        moved = true;
                    }
                }
                if (!moved) break;
            }
            // As the hips tip forward, keep the maid's rear panels hanging
            // below the tail and radially outside the thighs.
            if (skirtGuide > 0) {
                const auto hem = std::clamp((float(index) - 3.f) / 4.f, 0.f, 1.f);
                const auto guideRise = std::lerp(0.f, -.48f, hem);
                const auto rise = std::min(XMVectorGetY(direction), std::lerp(1.f, guideRise, skirtGuide));
                const auto horizontal = directionOr(XMVectorSetY(direction, 0.f), outward);
                const auto radial = directionOr(XMVectorLerp(horizontal, outward, skirtGuide), outward);
                direction = XMVectorSetY(radial * std::sqrt(std::max(0.f, 1.f - rise * rise)), rise);
            }
            const auto next = origin + direction * joint.length;
            joint.previous = XMVector3TransformCoord(current, inverseCenter);
            joint.current = XMVector3TransformCoord(next, inverseCenter);
            world[joint.node] = base * rotationBetween(restDirection, direction);
            world[joint.node].r[3] = origin;
        }
    }
}
}
