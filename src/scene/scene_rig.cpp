#include "scene_rig.h"
#include "render/camera.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace zzz {
using namespace DirectX;

namespace {
XMVECTOR vector(const Vector3& v, float w)
{
    return XMVectorSet(v[0], v[1], v[2], w);
}

const unsigned char* packedData(const tinygltf::Model& model, int index, std::size_t offset, std::size_t bytes)
{
    const auto& view = model.bufferViews.at(index);
    const auto& data = model.buffers.at(view.buffer).data;
    if (offset > view.byteLength || bytes > view.byteLength - offset ||
        view.byteOffset > data.size() || view.byteLength > data.size() - view.byteOffset)
        throw std::runtime_error("Invalid GLB morph target buffer range");
    return data.data() + view.byteOffset + offset;
}

JointMatrices matrices(FXMMATRIX world)
{
    return {world, XMMatrixTranspose(XMMatrixInverse(nullptr, world))};
}

struct SeatedFrame {
    float breath, shake;
    double seconds;
};

float ease(float t)
{
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

XMMATRIX movement(FXMMATRIX rest, float pitch, float yaw = 0, float roll = 0)
{
    // Unity reflects glTF in Z and evaluates Euler rotations in Z-X-Y order.
    return XMMatrixRotationZ(XMConvertToRadians(roll)) * XMMatrixRotationX(XMConvertToRadians(-pitch)) *
        XMMatrixRotationY(XMConvertToRadians(-yaw)) * rest;
}

XMMATRIX localPose(const PoseNode& node, const SeatedFrame& frame)
{
    switch (node.motion) {
    case MotionBone::chest: {
        auto chest = movement(node.rest, .35f * frame.breath);
        chest.r[3] += XMVectorSet(0, .0012f * frame.breath, 0, 0);
        return chest;
    }
    case MotionBone::head: return movement(node.rest, .4f * std::sin(frame.seconds * .73f),
        .65f * std::sin(frame.seconds * .41f), .25f * std::sin(frame.seconds * .57f));
    case MotionBone::leftCalf: return movement(node.rest, .7f * frame.shake);
    case MotionBone::leftFoot: return movement(node.rest, 2.4f * frame.shake, 0, .35f * frame.shake);
    case MotionBone::rightFoot: return movement(node.rest, .25f * frame.shake);
    case MotionBone::none: return node.rest;
    }
    return node.rest;
}
} // namespace

Accessor::Accessor(const tinygltf::Model& model, int index)
    : accessor(model.accessors.at(index))
{
    const auto& view = model.bufferViews.at(accessor.bufferView);
    const auto& buffer = model.buffers.at(view.buffer).data;
    const auto offset = view.byteOffset + accessor.byteOffset;
    const auto size = tinygltf::GetComponentSizeInBytes(accessor.componentType) *
        tinygltf::GetNumComponentsInType(accessor.type);
    stride = std::size_t(accessor.ByteStride(view));
    if (size <= 0 || stride < std::size_t(size) || accessor.sparse.isSparse ||
        offset > buffer.size() || (accessor.count &&
        (accessor.count - 1) * stride + size > buffer.size() - offset))
        throw std::runtime_error("Unsupported or invalid GLB accessor");
    data = buffer.data() + offset;
}

template <std::size_t N>
std::array<float, N> Accessor::floats(std::size_t i) const
{
    if (accessor.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT ||
        tinygltf::GetNumComponentsInType(accessor.type) != N || i >= accessor.count)
        throw std::runtime_error("Expected a float vector in character GLB");
    std::array<float, N> result;
    std::memcpy(result.data(), data + i * stride, sizeof(result));
    return result;
}

template std::array<float, 1> Accessor::floats<1>(std::size_t) const;
template std::array<float, 2> Accessor::floats<2>(std::size_t) const;
template std::array<float, 3> Accessor::floats<3>(std::size_t) const;
template std::array<float, 4> Accessor::floats<4>(std::size_t) const;
template std::array<float, 16> Accessor::floats<16>(std::size_t) const;

std::uint32_t Accessor::integer(std::size_t i, std::size_t component) const
{
    const auto* value = data + i * stride +
        component * tinygltf::GetComponentSizeInBytes(accessor.componentType);
    switch (accessor.componentType) {
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE: return *value;
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT: {
        std::uint16_t result;
        std::memcpy(&result, value, sizeof(result));
        return result;
    }
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT: {
        std::uint32_t result;
        std::memcpy(&result, value, sizeof(result));
        return result;
    }
    default: throw std::runtime_error("Unsupported GLB index type");
    }
}

std::array<float, 4> Accessor::weights(std::size_t i) const
{
    if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) return floats<4>(i);
    const float denominator = accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT ? 65535.f : 255.f;
    return {integer(i, 0) / denominator, integer(i, 1) / denominator,
        integer(i, 2) / denominator, integer(i, 3) / denominator};
}

std::vector<Vector3> morphVectors(const tinygltf::Model& model, int index, std::size_t count)
{
    const auto& accessor = model.accessors.at(index);
    if (accessor.count != count || accessor.type != TINYGLTF_TYPE_VEC3 ||
        accessor.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT)
        throw std::runtime_error("Character GLB morph target must match the primitive");
    std::vector<Vector3> values(count);
    if (accessor.bufferView >= 0) {
        const auto stride = std::size_t(accessor.ByteStride(model.bufferViews.at(accessor.bufferView)));
        if (stride < sizeof(Vector3)) throw std::runtime_error("Invalid morph target stride");
        if (count) {
            const auto* bytes = packedData(model, accessor.bufferView, accessor.byteOffset,
                (count - 1) * stride + sizeof(Vector3));
            for (std::size_t i = 0; i < count; ++i)
                std::memcpy(values[i].data(), bytes + i * stride, sizeof(Vector3));
        }
    }
    const auto& sparse = accessor.sparse;
    if (sparse.isSparse) {
        const int type = sparse.indices.componentType;
        if (type != TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE && type != TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT &&
            type != TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
            throw std::runtime_error("Invalid sparse morph index type");
        const auto stride = std::size_t(tinygltf::GetComponentSizeInBytes(type));
        const auto size = std::size_t(sparse.count);
        if (size > count) throw std::runtime_error("Sparse morph has too many entries");
        const auto* indices = packedData(model, sparse.indices.bufferView, sparse.indices.byteOffset, size * stride);
        const auto* bytes = packedData(model, sparse.values.bufferView, sparse.values.byteOffset, size * sizeof(Vector3));
        for (std::size_t i = 0; i < size; ++i) {
            std::uint32_t vertex = 0;
            std::memcpy(&vertex, indices + i * stride, stride);
            std::memcpy(values.at(vertex).data(), bytes + i * sizeof(Vector3), sizeof(Vector3));
        }
    }
    return values;
}

XMMATRIX localMatrix(const tinygltf::Node& node)
{
    if (node.matrix.size() == 16) {
        // glTF stores column-major transforms. DirectXMath uses row vectors.
        XMFLOAT4X4 matrix;
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col)
                matrix.m[row][col] = float(node.matrix[row * 4 + col]);
        return XMLoadFloat4x4(&matrix);
    }
    auto matrix = XMMatrixIdentity();
    if (node.scale.size() == 3)
        matrix = XMMatrixScaling(float(node.scale[0]), float(node.scale[1]), float(node.scale[2]));
    if (node.rotation.size() == 4)
        matrix *= XMMatrixRotationQuaternion(XMVectorSet(float(node.rotation[0]), float(node.rotation[1]),
            float(node.rotation[2]), float(node.rotation[3])));
    if (node.translation.size() == 3)
        matrix *= XMMatrixTranslation(float(node.translation[0]), float(node.translation[1]), float(node.translation[2]));
    return matrix;
}

MotionBone motionBone(std::string_view name)
{
    if (name == "上半身2") return MotionBone::chest;
    if (name == "頭") return MotionBone::head;
    if (name == "ひざ.L") return MotionBone::leftCalf;
    if (name == "足首.L") return MotionBone::leftFoot;
    if (name == "足首.R") return MotionBone::rightFoot;
    return MotionBone::none;
}

XMMATRIX LocalTransform::matrix() const
{
    return XMMatrixScalingFromVector(scale) * XMMatrixRotationQuaternion(rotation) *
        XMMatrixTranslationFromVector(translation);
}

void MotionClip::sample(double seconds, std::vector<LocalTransform>& pose, bool loop) const
{
    const float time = loop ? float(std::fmod(seconds, times.back()))
                            : std::clamp(float(seconds), 0.f, times.back());
    const auto next = std::upper_bound(times.begin(), times.end(), time);
    const auto right = std::min(std::size_t(next - times.begin()), times.size() - 1);
    const auto left = right - 1;
    const float weight = (time - times[left]) / (times[right] - times[left]);
    for (const auto& track : tracks) {
        auto& node = pose[track.node];
        const auto a = track.keys[left], b = track.keys[right];
        switch (track.path) {
        case TrackPath::translation: node.translation = XMVectorLerp(a, b, weight); break;
        case TrackPath::rotation: node.rotation = XMQuaternionSlerp(a, b, weight); break;
        case TrackPath::scale: node.scale = XMVectorLerp(a, b, weight); break;
        }
    }
}

void bakeVertices(const PoseMesh& mesh, const std::vector<XMMATRIX>& world, const std::vector<SkinPose>& skins,
    Primitive& primitive, float blink, const MouthPose& mouth, const std::array<float, 2>& extra,
    const std::array<float, 2>& expression)
{
    auto& vertices = primitive.vertices;
    const auto rigid = matrices(world.at(mesh.node));
    const auto* skin = mesh.skin >= 0 ? &skins.at(mesh.skin).matrices : nullptr;
    const std::array weights{blink, mouth[0], mouth[1], mouth[2], mouth[3], mouth[4], extra[0], extra[1],
        expression[0], expression[1]};
    std::array<std::size_t, weights.size()> active{};
    std::size_t count = 0;
    for (std::size_t j = 0; j < weights.size(); ++j)
        if (weights[j] != 0 && (!mesh.morphs[j].positions.empty() || !mesh.morphs[j].normals.empty()))
            active[count++] = j;
    vertices.resize(mesh.source.size());
    const auto inf = std::numeric_limits<float>::infinity();
    auto minimum = XMVectorReplicate(inf), maximum = XMVectorReplicate(-inf);
    for (std::size_t i = 0; i < mesh.source.size(); ++i) {
        const auto& source = mesh.source[i];
        auto position = vector(source.position, 1);
        auto normal = vector(source.normal, 0);
        auto smoothNormal = vector(source.smoothNormal, 0);
        for (std::size_t j = 0; j < count; ++j) {
            const auto& morph = mesh.morphs[active[j]];
            const auto weight = weights[active[j]];
            if (!morph.positions.empty()) position += vector(morph.positions[i], 0) * weight;
            if (!morph.normals.empty()) {
                const auto dn = vector(morph.normals[i], 0) * weight;
                normal += dn;
                smoothNormal += dn;
            }
        }
        XMVECTOR transformedPosition, transformedNormal, transformedSmooth;
        if (skin) {
            // Inverse binds and joint world matrices already include the root.
            transformedPosition = XMVectorZero();
            transformedNormal = XMVectorZero();
            transformedSmooth = XMVectorZero();
            const auto& influence = mesh.weights[i];
            for (std::size_t j = 0; j < influence.weights.size(); ++j) {
                const float weight = influence.weights[j];
                if (weight == 0) continue;
                const auto& joint = (*skin)[influence.joints[j]];
                transformedPosition += XMVector3TransformCoord(position, joint.position) * weight;
                transformedNormal += XMVector3TransformNormal(normal, joint.normal) * weight;
                transformedSmooth += XMVector3TransformNormal(smoothNormal, joint.normal) * weight;
            }
        } else {
            transformedPosition = XMVector3TransformCoord(position, rigid.position);
            transformedNormal = XMVector3TransformNormal(normal, rigid.normal);
            transformedSmooth = XMVector3TransformNormal(smoothNormal, rigid.normal);
        }
        minimum = XMVectorMin(minimum, transformedPosition);
        maximum = XMVectorMax(maximum, transformedPosition);
        XMFLOAT3 p, n, sn;
        XMStoreFloat3(&p, transformedPosition);
        XMStoreFloat3(&n, XMVector3Normalize(transformedNormal));
        XMStoreFloat3(&sn, XMVector3Normalize(transformedSmooth));
        vertices[i] = {{p.x, p.y, p.z}, {n.x, n.y, n.z}, {sn.x, sn.y, sn.z}, source.uv};
    }
    XMFLOAT3 low, high;
    XMStoreFloat3(&low, minimum);
    XMStoreFloat3(&high, maximum);
    primitive.bounds = {{low.x, low.y, low.z}, {high.x, high.y, high.z}};
}

void collectPose(const tinygltf::Model& model, std::vector<PoseNode>& nodes, int index, int parent)
{
    const auto& node = model.nodes.at(index);
    nodes.push_back({index, parent, localMatrix(node), motionBone(node.name)});
    for (int child : node.children) collectPose(model, nodes, child, index);
}

std::vector<SkinPose> loadSkins(const tinygltf::Model& model)
{
    std::vector<SkinPose> skins;
    for (const auto& skin : model.skins) {
        SkinPose pose;
        std::optional<Accessor> inverseBind;
        if (skin.inverseBindMatrices >= 0) inverseBind.emplace(model, skin.inverseBindMatrices);
        for (std::size_t i = 0; i < skin.joints.size(); ++i) {
            auto bind = XMMatrixIdentity();
            if (inverseBind) {
                const auto values = inverseBind->floats<16>(i);
                XMFLOAT4X4 matrix;
                std::memcpy(&matrix, values.data(), sizeof(matrix));
                bind = XMLoadFloat4x4(&matrix);
            }
            pose.bind.push_back({skin.joints[i], bind});
        }
        pose.matrices.resize(pose.bind.size());
        skins.push_back(std::move(pose));
    }
    return skins;
}

MotionClip loadClip(const tinygltf::Model& model, std::string_view name)
{
    const auto source = std::find_if(model.animations.begin(), model.animations.end(),
        [name](const auto& clip) { return clip.name == name; });
    if (source == model.animations.end() || source->samplers.empty())
        throw std::runtime_error("Missing baked motion: " + std::string(name));

    MotionClip clip;
    const int clock = source->samplers.front().input;
    const Accessor times(model, clock);
    for (std::size_t i = 0; i < times.accessor.count; ++i) {
        const float frame = times.floats<1>(i)[0];
        if (!std::isfinite(frame) || (i == 0 ? frame != 0 : frame <= clip.times.back()))
            throw std::runtime_error("Invalid motion timing");
        clip.times.push_back(frame);
    }
    if (clip.times.size() < 2) throw std::runtime_error("Motion needs at least two samples");
    for (const auto& channel : source->channels) {
        const auto& sampler = source->samplers.at(channel.sampler);
        if (sampler.input != clock || sampler.interpolation != "LINEAR" ||
            channel.target_node < 0 || std::size_t(channel.target_node) >= model.nodes.size())
            throw std::runtime_error("Unsupported baked motion channel");
        const auto kind = channel.target_path;
        TrackPath path;
        if (kind == "translation") path = TrackPath::translation;
        else if (kind == "rotation") path = TrackPath::rotation;
        else if (kind == "scale") path = TrackPath::scale;
        else throw std::runtime_error("Unsupported motion property: " + kind);
        MotionTrack track{channel.target_node, path};
        const Accessor output(model, sampler.output);
        if (output.accessor.count != clip.times.size()) throw std::runtime_error("Motion sample count does not match");
        track.keys.reserve(clip.times.size());
        for (std::size_t i = 0; i < clip.times.size(); ++i) {
            if (path == TrackPath::rotation) {
                const auto q = output.floats<4>(i);
                track.keys.push_back(XMQuaternionNormalize(XMVectorSet(q[0], q[1], q[2], q[3])));
            } else {
                track.keys.push_back(vector(output.floats<3>(i), 0));
            }
        }
        clip.tracks.push_back(std::move(track));
    }
    return clip;
}

float ActorRig::blink(double seconds)
{
    if (seconds >= nextBlink) {
        blinkStart = nextBlink;
        nextBlink = seconds + std::uniform_real_distribution<double>(3.2, 6.2)(random);
    }
    const double age = seconds - blinkStart;
    return blinkStart >= 0 && age >= 0 && age < .22 ? float(std::sin(age * std::numbers::pi / .22)) : 0.f;
}

void ActorRig::updateSkins()
{
    for (auto& skin : skins)
        for (std::size_t i = 0; i < skin.bind.size(); ++i)
            skin.matrices[i] = matrices(skin.bind[i].inverseBind * world.at(skin.bind[i].node));
}

void ActorRig::applyMeshes(std::vector<Primitive>& primitives, float blinkWeight, const MouthPose& mouth,
    bool helmetExpression) const
{
    std::array<float, 2> expression{};
    if (helmetExpression) {
        const float maxMouth = std::max({mouth[0], mouth[1], mouth[2], mouth[3], mouth[4]});
        expression[0] = std::clamp(1.f - 0.70f * blinkWeight, 0.f, 1.f);
        expression[1] = std::clamp(1.f - maxMouth * 2.5f, 0.f, 1.f);
    }
    for (const auto& mesh : meshes) {
        std::array<float, 2> extra{};
        if (mesh.weightNode >= 0 && std::size_t(mesh.weightNode) < current.size()) {
            XMFLOAT3 w;
            XMStoreFloat3(&w, current[mesh.weightNode].translation);
            extra = {w.x, w.y};
        }
        bakeVertices(mesh, world, skins, primitives.at(mesh.primitive), blinkWeight, mouth, extra, expression);
    }
    if (seatedRibbon && backrest) {
        // Tuck seated back-ribbon vertices that dip through the front of the backrest.
        const auto front = backrest->maximum[0] + .0015f;
        constexpr float depth = .008f;
        auto& ribbon = primitives.at(*seatedRibbon);
        for (auto& vertex : ribbon.vertices) {
            auto& [x, y, z] = vertex.position;
            if (x >= front + depth) continue;
            const auto influence = ease((y - backrest->minimum[1] + .055f) / .032f) *
                ease((backrest->maximum[1] + .03f - y) / .03f) *
                ease((z - backrest->minimum[2] + .026f) / .026f) *
                ease((backrest->maximum[2] + .026f - z) / .026f);
            if (influence == 0) continue;
            const auto stretch = std::exp((x - front - depth) / depth);
            x += (front + depth * stretch - x) * influence;
            ribbon.bounds.maximum[0] = std::max(ribbon.bounds.maximum[0], x);
            auto& [nx, ny, nz] = vertex.normal;
            XMFLOAT3 normal;
            XMStoreFloat3(&normal, XMVector3Normalize(
                XMVectorSet(nx / std::max(.01f, std::lerp(1.f, stretch, influence)), ny, nz, 0)));
            vertex.normal = {normal.x, normal.y, normal.z};
            vertex.smoothNormal = vertex.normal;
        }
    }
}

void ActorRig::blendPose(float weight)
{
    for (std::size_t i = 0; i < current.size(); ++i) {
        auto& pose = current[i];
        const auto& other = last[i];
        pose.translation = XMVectorLerp(pose.translation, other.translation, weight);
        pose.rotation = XMQuaternionSlerp(pose.rotation, other.rotation, weight);
        pose.scale = XMVectorLerp(pose.scale, other.scale, weight);
    }
}

void ActorRig::sampleStanding(double seconds, double idleSeconds, const PickupMotion& pickup, float pickupWeight,
    std::optional<ManualIdle> manual)
{
    current = rest;
    const auto dragSeconds = std::max(0., seconds - pickup.clipStart);
    if (pickupWeight == 1.f) {
        pickupMotion.sample(dragSeconds, current);
        return;
    }
    const auto idleCount = standingIdles.size();
    if (manual && seconds >= manual->started && manual->slot < idleCount) {
        standingIdles.at(manual->slot).sample(seconds - manual->started, current);
    } else if (idleCount > 0) {
        const auto [rawSlot, phase] = Scene::standingIdle(idleSeconds);
        const auto slot = rawSlot % idleCount;
        standingIdles[slot].sample(phase, current);
        if (idleSeconds >= 30 && phase < 1) {
            last = rest;
            standingIdles[(slot + idleCount - 1) % idleCount].sample(30 + phase, last);
            blendPose(float(1 - phase));
        }
    }
    if (pickupWeight > 0) {
        last = rest;
        pickupMotion.sample(dragSeconds, last);
        blendPose(pickupWeight);
    }
}

void ActorRig::updateMotionWorld()
{
    updateWorld([&](const PoseNode& node) -> const XMMATRIX& {
        return motionLocal[node.index] = current[node.index].matrix();
    });
}

void ActorRig::animateStanding(std::vector<Primitive>& primitives, double seconds, const PickupMotion& pickup,
    const MouthPose& mouth, bool simulate, std::optional<ManualIdle> manual, std::optional<double> idleSeconds,
    bool helmetExpression)
{
    const double idleShift = idleSeconds ? (*idleSeconds - seconds) : 0.0;
    if (simulate) {
        constexpr double step = 1. / 60;
        const auto advance = [&](double time, bool reset) {
            const auto pickupWeight = pickup.weight(time);
            sampleStanding(time, std::max(0.0, time + idleShift), pickup, pickupWeight, manual);
            updateMotionWorld();
            springs.step(motionLocal, world, root, reset ? 0.f : float(step), pickupWeight, reset);
        };
        if (!springTime || seconds < *springTime || seconds - *springTime > .25) {
            springTime = std::max(0., seconds - .75);
            advance(*springTime, true);
        }
        for (auto next = *springTime + step; next > *springTime && next <= seconds + 1e-8; next += step) {
            *springTime = next;
            advance(*springTime, false);
        }
    } else {
        springTime.reset();
        sampleStanding(seconds, idleSeconds.value_or(seconds), pickup, pickup.weight(seconds), manual);
        updateMotionWorld();
    }
    updateSkins();
    applyMeshes(primitives, blink(seconds), mouth, helmetExpression);
}

StandingBounds ActorRig::measureStanding(std::vector<Primitive>& primitives)
{
    const float inf = std::numeric_limits<float>::infinity();
    const Bounds empty{{inf, inf, inf}, {-inf, -inf, -inf}};
    const Bounds emptyProjection{{inf, inf, 0}, {-inf, -inf, 0}};
    StandingBounds bounds{empty, emptyProjection, emptyProjection};
    const CameraAxes axes;
    const auto include = [&](Bounds& projected) {
        updateSkins();
        applyMeshes(primitives, 0);
        for (const auto& primitive : primitives) {
            if (primitive.sharedVertices || primitive.watermelonHelmet) continue;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                bounds.world.minimum[axis] = std::min(bounds.world.minimum[axis], primitive.bounds.minimum[axis]);
                bounds.world.maximum[axis] = std::max(bounds.world.maximum[axis], primitive.bounds.maximum[axis]);
            }
            for (const auto& vertex : primitive.vertices) {
                const auto x = project(vertex.position, axes.right);
                const auto y = project(vertex.position, axes.up);
                projected.minimum[0] = std::min(projected.minimum[0], x);
                projected.maximum[0] = std::max(projected.maximum[0], x);
                projected.minimum[1] = std::min(projected.minimum[1], y);
                projected.maximum[1] = std::max(projected.maximum[1], y);
            }
        }
    };
    const auto includePose = [&](const MotionClip& clip, double seconds, bool pickup) {
        current = rest;
        clip.sample(seconds, current);
        updateMotionWorld();
        auto& projected = pickup ? bounds.pickup : bounds.idle;
        include(projected);
        for (int frame = 0; frame < 12; ++frame) {
            updateMotionWorld();
            springs.step(motionLocal, world, root, 1.f / 60, pickup ? 1.f : 0.f, frame == 0);
        }
        include(projected);
    };
    for (const auto& clip : standingIdles)
        for (int i = 0; i < 8; ++i) includePose(clip, clip.times.back() * i / 8, false);
    for (int i = 0; i < 8; ++i) includePose(pickupMotion, pickupMotion.times.back() * i / 8, true);
    includePose(pickupMotion, .4, true);
    includePose(pickupMotion, .8, true);
    return bounds;
}

StandingBounds ActorRig::measureUnifiedAvatar(std::vector<Primitive>& primitives)
{
    const float inf = std::numeric_limits<float>::infinity();
    const Bounds empty{{inf, inf, inf}, {-inf, -inf, -inf}};
    const Bounds emptyProjection{{inf, inf, 0}, {-inf, -inf, 0}};
    StandingBounds bounds{empty, emptyProjection, emptyProjection};
    const CameraAxes axes;
    const auto include = [&] {
        updateSkins();
        applyMeshes(primitives, 0);
        for (const auto& primitive : primitives) {
            if (primitive.sharedVertices || primitive.watermelonHelmet) continue;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                bounds.world.minimum[axis] = std::min(bounds.world.minimum[axis], primitive.bounds.minimum[axis]);
                bounds.world.maximum[axis] = std::max(bounds.world.maximum[axis], primitive.bounds.maximum[axis]);
            }
            for (const auto& vertex : primitive.vertices) {
                const auto x = project(vertex.position, axes.right);
                const auto y = project(vertex.position, axes.up);
                bounds.idle.minimum[0] = std::min(bounds.idle.minimum[0], x);
                bounds.idle.maximum[0] = std::max(bounds.idle.maximum[0], x);
                bounds.idle.minimum[1] = std::min(bounds.idle.minimum[1], y);
                bounds.idle.maximum[1] = std::max(bounds.idle.maximum[1], y);
            }
        }
    };
    for (int i = 0; i <= 8; ++i) {
        current = rest;
        seatTransition.sample(seatTransition.times.back() * i / 8.0, current, false);
        updateMotionWorld();
        include();
    }
    bounds.pickup = bounds.idle;
    return bounds;
}

Scene::Scene() = default;
Scene::~Scene() = default;
Scene::Scene(Scene&&) noexcept = default;
Scene& Scene::operator=(Scene&&) noexcept = default;

std::optional<HeadTarget> Scene::headTarget() const
{
    if (rig_->headNode < 0) return std::nullopt;
    const auto& head = rig_->world.at(rig_->headNode);
    XMFLOAT3 center;
    XMStoreFloat3(&center, XMVector3TransformCoord(XMVectorSet(0, .10f, 0, 1), head));
    return HeadTarget{{center.x, center.y, center.z}, .12f * XMVectorGetX(XMVector3Length(head.r[0]))};
}

HeadAxes Scene::headAxes() const
{
    HeadAxes axes{};
    const auto& lm = rig_->faceLandmarks;
    if (!lm.sourcePrimitive || lm.center.empty() || lm.plusU.empty() || lm.minusU.empty()) return axes;
    const auto& verts = primitives.at(*lm.sourcePrimitive).vertices;
    XMVECTOR fwd = XMVectorZero();
    for (const auto idx : lm.center) fwd += vector(verts[idx].normal, 0);
    if (XMVectorGetX(XMVector3LengthSq(fwd)) < 1e-8f) return axes;
    fwd = XMVector3Normalize(fwd);

    XMVECTOR posPlus = XMVectorZero(), posMinus = XMVectorZero();
    for (const auto idx : lm.plusU) posPlus += vector(verts[idx].position, 0);
    for (const auto idx : lm.minusU) posMinus += vector(verts[idx].position, 0);
    posPlus /= float(lm.plusU.size());
    posMinus /= float(lm.minusU.size());
    XMVECTOR right = posPlus - posMinus;
    right = right - fwd * XMVector3Dot(right, fwd);
    if (XMVectorGetX(XMVector3LengthSq(right)) < 1e-8f) return axes;
    right = XMVector3Normalize(right);

    XMFLOAT3 f, r;
    XMStoreFloat3(&f, fwd);
    XMStoreFloat3(&r, right);
    return {{f.x, f.y, f.z}, {r.x, r.y, r.z}};
}

void Scene::animateSeated(double seconds, const MouthPose& mouth)
{
    auto& rig = *rig_;
    const float phase = float(std::fmod(seconds, 11.0));
    const float shake = float(std::sin(seconds * 7)) * ease(phase / .7f) * (1 - ease(phase - 3.5f));
    const SeatedFrame frame{float(std::sin(seconds * 1.55)), shake, seconds};
    rig.updateTransforms([&](const PoseNode& node) { return seconds == 0 ? node.rest : localPose(node, frame); });
    rig.applyMeshes(primitives, rig.blink(seconds), mouth, watermelonHelmet_);
}

std::pair<std::size_t, double> Scene::standingIdle(double seconds)
{
    return {std::size_t(std::fmod(seconds, 120.0) / 30.0), std::fmod(seconds, 30.0)};
}

float PickupMotion::weight(double seconds) const
{
    constexpr double transitionSeconds = .28;
    if (seconds < clipStart) return 0;
    const auto phase = ease(float((seconds - transitionStart) / transitionSeconds));
    return std::lerp(initialWeight, held ? 1.f : 0.f, phase);
}

void PickupMotion::setHeld(double seconds, bool next)
{
    if (held == next) return;
    initialWeight = weight(seconds);
    if (next && initialWeight == 0) clipStart = seconds;
    transitionStart = seconds;
    held = next;
}

void Scene::animateStanding(double seconds, const PickupMotion& pickup, const MouthPose& mouth, bool springs,
    std::optional<ManualIdle> manual, std::optional<double> idleSeconds)
{
    rig_->animateStanding(primitives, seconds, pickup, mouth, springs, manual, idleSeconds, watermelonHelmet_);
}

void Scene::setStandingPlacement(std::array<float, 3> translation, float yawRadians)
{
    const std::array<float, 4> next{translation[0], translation[1], translation[2], yawRadians};
    if (standingPlacement_ == next) return;
    standingPlacement_ = next;
    rig_->root = XMMatrixRotationY(XM_PI + yawRadians) *
        XMMatrixTranslation(translation[0], translation[1], translation[2]);
    rig_->springTime.reset();
}

void Scene::animateSeatTransition(double transitionSeconds, double idleSeconds, const MouthPose& mouth)
{
    seatedPropsVisible_ = transitionSeconds >= seatTransitionDuration - 1e-4;
    auto& rig = *rig_;
    rig.current = rig.rest;
    rig.seatTransition.sample(transitionSeconds, rig.current, false);
    const float seatBlend = ease(float((transitionSeconds - (seatTransitionDuration - 0.45)) / 0.45));
    if (seatBlend > 1e-4f && idleSeconds > 0.0) {
        const auto applyLocalDelta = [&](int nodeIndex, float rxDeg, float ryDeg, float rzDeg) {
            if (nodeIndex < 0 || std::size_t(nodeIndex) >= rig.current.size()) return;
            const XMVECTOR delta = XMQuaternionMultiply(
                XMQuaternionMultiply(
                    XMQuaternionRotationAxis(XMVectorSet(0.f, 0.f, 1.f, 0.f), XMConvertToRadians(rzDeg)),
                    XMQuaternionRotationAxis(XMVectorSet(1.f, 0.f, 0.f, 0.f), XMConvertToRadians(rxDeg))),
                XMQuaternionRotationAxis(XMVectorSet(0.f, 1.f, 0.f, 0.f), XMConvertToRadians(ryDeg)));
            rig.current[nodeIndex].rotation = XMQuaternionNormalize(
                XMQuaternionMultiply(delta, rig.current[nodeIndex].rotation));
        };
        const double t = idleSeconds;
        // Gentle continuous left-leg sway plus periodic playful foot-bob wave.
        const double legCycle = std::fmod(t, 9.0);
        const float burst = ease(float(legCycle / 0.65)) * (1.f - ease(float((legCycle - 3.6) / 0.85)));
        const float legSwing = float(std::sin(t * 2.2)) * 0.45f + float(std::sin(t * 5.6)) * burst;
        const float footLag = float(std::sin(t * 2.2 - 0.45)) * 0.45f + float(std::sin(t * 5.6 - 0.35)) * burst;
        applyLocalDelta(rig.clsLeftKnee, seatBlend * 2.2f * legSwing, 0.f, 0.f);
        applyLocalDelta(rig.clsLeftAnkle, seatBlend * 5.2f * footLag, 0.f, seatBlend * 0.9f * legSwing);
        // Gentle sway of the lollipop-holding left forearm and wrist.
        const float armWave = float(std::sin(t * 1.35));
        const float armSide = float(std::sin(t * 0.88 + 0.7));
        const float wristRock = float(std::sin(t * 1.65 - 0.35));
        const float wristTilt = float(std::sin(t * 1.05 + 0.4));
        applyLocalDelta(rig.clsLeftElbow, seatBlend * 1.8f * armSide, 0.f, seatBlend * 3.4f * armWave);
        applyLocalDelta(rig.clsLeftWrist, seatBlend * 10.5f * wristRock, 0.f, seatBlend * 4.2f * wristTilt);
        // Subtle seated breathing and relaxed head drift.
        const float breath = float(std::sin(t * 1.55));
        applyLocalDelta(rig.clsChest, seatBlend * 0.55f * breath, 0.f, 0.f);
        applyLocalDelta(rig.clsChest2, seatBlend * 0.50f * float(std::sin(t * 1.55 - 0.25)), 0.f, 0.f);
        applyLocalDelta(rig.clsHead, seatBlend * 0.9f * float(std::sin(t * 0.73)),
            seatBlend * 0.7f * float(std::sin(t * 0.57)),
            seatBlend * 1.6f * float(std::sin(t * 0.41)));
    }
    rig.updateMotionWorld();
    rig.updateSkins();
    rig.applyMeshes(primitives, rig.blink(idleSeconds), mouth, watermelonHelmet_);
    if (rig.cameraNode >= 0) {
        const auto& cam = rig.world.at(rig.cameraNode);
        UnifiedCamera next = unifiedCamera_.value_or(UnifiedCamera{});
        XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(next.right.data()), XMVector3Normalize(cam.r[0]));
        XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(next.up.data()), XMVector3Normalize(-cam.r[2]));
        XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(next.forward.data()), XMVector3Normalize(-cam.r[1]));
        XMStoreFloat3(reinterpret_cast<XMFLOAT3*>(next.position.data()), cam.r[3]);
        unifiedCamera_ = next;
    }
}

SpringSummary Scene::springSummary() const
{
    const auto& springs = rig_->springs;
    return {springs.groupCount(), springs.colliderCount(), springs.contacts(), springs.skirtMargin()};
}

} // namespace zzz
