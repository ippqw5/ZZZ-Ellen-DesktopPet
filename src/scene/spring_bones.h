#pragma once

#include "characters/character.h"

#include <DirectXMath.h>

#include <span>
#include <vector>

namespace tinygltf {
class Model;
}

namespace zzz {
class SpringBones {
public:
    void load(const tinygltf::Model& model, std::span<const DirectX::XMMATRIX> restWorld, const OutfitSpec& outfit);
    void step(std::span<const DirectX::XMMATRIX> local, std::span<DirectX::XMMATRIX> world,
        const DirectX::XMMATRIX& root, float delta, float pickupWeight, bool reset);
    std::size_t groupCount() const { return groups_.size(); }
    std::size_t colliderCount() const { return colliders_.size(); }
    unsigned contacts() const { return contacts_; }
    float skirtMargin() const { return skirtMargin_; }

private:
    struct Joint {
        int node, parent;
        DirectX::XMVECTOR localTip, previous, current;
        float length;
    };

    struct Collider {
        int node;
        DirectX::XMVECTOR offset;
        float radius;
    };

    struct Group {
        std::vector<Joint> joints;
        std::vector<std::size_t> colliders;
        DirectX::XMVECTOR gravity;
        int center;
        float stiffness, drag, radius;
        bool extraSkirtMargin;
        float rearSkirtWeight = 0.f;
        DirectX::XMVECTOR rearSkirtRadial;
    };

    struct Sphere {
        DirectX::XMVECTOR position;
        float radius;
    };

    std::vector<Group> groups_;
    std::vector<Collider> colliders_;
    std::vector<Sphere> worldSpheres_;
    float pickupMargin_ = 0;
    float skirtMargin_ = 0;
    unsigned contacts_ = 0;
};
}
