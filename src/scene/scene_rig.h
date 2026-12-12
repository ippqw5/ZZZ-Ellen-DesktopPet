#pragma once

#include "scene.h"
#include "spring_bones.h"

#include <tiny_gltf.h>
#include <DirectXMath.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string_view>
#include <vector>

namespace zzz {
using Vector3 = std::array<float, 3>;

struct Accessor {
    const tinygltf::Accessor& accessor;
    const unsigned char* data;
    std::size_t stride;

    Accessor(const tinygltf::Model& model, int index);

    template <std::size_t N>
    std::array<float, N> floats(std::size_t i) const;

    std::uint32_t integer(std::size_t i, std::size_t component = 0) const;
    std::array<float, 4> weights(std::size_t i) const;
};

std::vector<Vector3> morphVectors(const tinygltf::Model& model, int index, std::size_t count);
DirectX::XMMATRIX localMatrix(const tinygltf::Node& node);

enum class MotionBone { none, chest, head, leftCalf, leftFoot, rightFoot };
MotionBone motionBone(std::string_view name);

struct PoseNode {
    int index, parent;
    DirectX::XMMATRIX rest;
    MotionBone motion;
};

struct LocalTransform {
    DirectX::XMVECTOR translation, rotation, scale;

    DirectX::XMMATRIX matrix() const;
};

enum class TrackPath { translation, rotation, scale };

struct MotionTrack {
    int node;
    TrackPath path;
    std::vector<DirectX::XMVECTOR> keys;
};

struct MotionClip {
    std::vector<float> times;
    std::vector<MotionTrack> tracks;

    void sample(double seconds, std::vector<LocalTransform>& pose, bool loop = true) const;
};

struct JointMatrices {
    DirectX::XMMATRIX position, normal;
};

struct JointBind {
    int node;
    DirectX::XMMATRIX inverseBind;
};

struct SkinPose {
    std::vector<JointBind> bind;
    std::vector<JointMatrices> matrices;
};

struct SkinWeights {
    std::array<std::uint32_t, 4> joints;
    std::array<float, 4> weights;
};

struct PoseMesh {
    struct Morph {
        std::vector<Vector3> positions, normals;
    };
    std::size_t primitive;
    int node, skin;
    std::vector<Vertex> source;
    std::vector<SkinWeights> weights;
    std::array<Morph, 10> morphs;
    int weightNode = -1;
};

void bakeVertices(const PoseMesh& mesh, const std::vector<DirectX::XMMATRIX>& world,
    const std::vector<SkinPose>& skins, Primitive& primitive,
    float blink = 0, const MouthPose& mouth = {}, const std::array<float, 2>& extra = {},
    const std::array<float, 2>& expression = {});

void collectPose(const tinygltf::Model& model, std::vector<PoseNode>& nodes, int index, int parent);
std::vector<SkinPose> loadSkins(const tinygltf::Model& model);
MotionClip loadClip(const tinygltf::Model& model, std::string_view name);

struct ActorRig {
    std::vector<PoseNode> nodes;
    std::vector<DirectX::XMMATRIX> world;
    std::vector<SkinPose> skins;
    std::vector<PoseMesh> meshes;
    DirectX::XMMATRIX root = DirectX::XMMatrixIdentity();
    std::vector<MotionClip> standingIdles;
    MotionClip pickupMotion;
    MotionClip seatTransition;
    std::vector<LocalTransform> rest, current, last;
    std::vector<DirectX::XMMATRIX> motionLocal;
    SpringBones springs;
    std::optional<double> springTime;
    std::optional<std::size_t> seatedRibbon;
    std::optional<Bounds> backrest;
    struct FaceLandmarks {
        std::optional<std::size_t> sourcePrimitive;
        std::vector<std::uint32_t> center, plusU, minusU;
    } faceLandmarks;
    int headNode = -1, cameraNode = -1;
    int clsChest = -1, clsChest2 = -1, clsHead = -1;
    int clsLeftKnee = -1, clsLeftAnkle = -1, clsLeftElbow = -1, clsLeftWrist = -1;
    std::array<float, 3> standingRootOffset{0.f, 0.f, 0.f};
    std::mt19937 random{std::random_device{}()};
    double nextBlink = 2.5, blinkStart = -1;

    float blink(double seconds);
    template <typename LocalAt>
    void updateWorld(LocalAt localAt)
    {
        for (const auto& node : nodes) {
            const auto local = localAt(node);
            world.at(node.index) = local * (node.parent < 0 ? root : world.at(node.parent));
        }
    }
    void updateSkins();
    template <typename LocalAt>
    void updateTransforms(LocalAt localAt)
    {
        updateWorld(localAt);
        updateSkins();
    }
    void applyMeshes(std::vector<Primitive>& primitives, float blinkWeight, const MouthPose& mouth = {},
        bool helmetExpression = false) const;
    void blendPose(float weight);
    void sampleStanding(double seconds, double idleSeconds, const PickupMotion& pickup, float pickupWeight,
        std::optional<ManualIdle> manual);
    void updateMotionWorld();
    void animateStanding(std::vector<Primitive>& primitives, double seconds, const PickupMotion& pickup,
        const MouthPose& mouth, bool simulate, std::optional<ManualIdle> manual,
        std::optional<double> idleSeconds = std::nullopt, bool helmetExpression = false);
    StandingBounds measureStanding(std::vector<Primitive>& primitives);
    StandingBounds measureUnifiedAvatar(std::vector<Primitive>& primitives);
};

} // namespace zzz
