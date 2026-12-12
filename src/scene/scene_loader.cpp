#define TINYGLTF_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "scene_rig.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <unordered_map>

namespace zzz {
using namespace DirectX;

namespace {
std::vector<unsigned char> readFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Missing asset: " + path.string());
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::array<int, 8> faceTargets(const CharacterSpec& character, const tinygltf::Mesh& mesh)
{
    std::array<int, 8> indices;
    indices.fill(-1);
    if (!mesh.extras.Has("targetNames")) return indices;
    const auto& names = mesh.extras.Get("targetNames");
    for (std::size_t i = 0; i < names.ArrayLen(); ++i) {
        const auto name = names.Get(int(i)).Get<std::string>();
        for (std::size_t key = 0; key < indices.size(); ++key) {
            if ((!character.canonicalMorphs[key].empty() && name == character.canonicalMorphs[key]) ||
                (!character.vrmMorphs[key].empty() && name == character.vrmMorphs[key]) ||
                (!character.altSeatedMorphs[key].empty() && name == character.altSeatedMorphs[key])) {
                indices[key] = int(i);
            }
        }
    }
    return indices;
}

struct PoseSources {
    int position, normal, uv, joints, weights;
    std::array<std::array<int, 2>, 8> morphs;
    bool operator==(const PoseSources&) const = default;
};

PoseSources poseSources(const tinygltf::Primitive& primitive, bool skinned, const std::array<int, 8>& face)
{
    const auto attribute = [](const auto& attributes, const char* name) {
        const auto found = attributes.find(name);
        return found == attributes.end() ? -1 : found->second;
    };
    PoseSources sources{primitive.attributes.at("POSITION"), primitive.attributes.at("NORMAL"),
        attribute(primitive.attributes, "TEXCOORD_0"),
        skinned ? primitive.attributes.at("JOINTS_0") : -1,
        skinned ? primitive.attributes.at("WEIGHTS_0") : -1};
    sources.morphs.fill({-1, -1});
    for (std::size_t key = 0; key < face.size(); ++key) {
        if (face[key] < 0 || std::size_t(face[key]) >= primitive.targets.size()) continue;
        const auto& target = primitive.targets[face[key]];
        sources.morphs[key] = {attribute(target, "POSITION"), attribute(target, "NORMAL")};
    }
    return sources;
}

PoseMesh readPoseMesh(const tinygltf::Model& model, const ActorRig& rig, const PoseSources& sources,
    std::size_t primitive, int node, int skin)
{
    PoseMesh pose{primitive, node, skin};
    const Accessor positions(model, sources.position), normals(model, sources.normal);
    std::optional<Accessor> uv, joints, weights;
    if (sources.uv >= 0) uv.emplace(model, sources.uv);
    if (skin >= 0) {
        joints.emplace(model, sources.joints);
        weights.emplace(model, sources.weights);
        pose.weights.reserve(positions.accessor.count);
    }
    pose.source.reserve(positions.accessor.count);
    for (std::size_t i = 0; i < positions.accessor.count; ++i) {
        const auto n = normals.floats<3>(i);
        pose.source.push_back({positions.floats<3>(i), n, n,
            uv ? uv->floats<2>(i) : std::array<float, 2>{}});
        if (joints) {
            SkinWeights influence{{}, weights->weights(i)};
            for (std::size_t j = 0; j < influence.joints.size(); ++j) {
                influence.joints[j] = joints->integer(i, j);
                if (influence.weights[j] != 0 && influence.joints[j] >= rig.skins.at(skin).bind.size())
                    throw std::runtime_error("Character GLB joint index is out of range");
            }
            pose.weights.push_back(influence);
        }
    }
    if (skin >= 0 && !pose.source.empty()) {
        struct PosKey {
            std::int64_t x, y, z;
            bool operator==(const PosKey&) const = default;
        };
        struct PosHash {
            std::size_t operator()(const PosKey& k) const noexcept
            {
                std::size_t h = std::hash<std::int64_t>{}(k.x);
                h ^= std::hash<std::int64_t>{}(k.y) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                h ^= std::hash<std::int64_t>{}(k.z) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                return h;
            }
        };
        const auto quantize = [](const std::array<float, 3>& p) -> PosKey {
            return {std::llround(double(p[0]) * 10000.0), std::llround(double(p[1]) * 10000.0),
                std::llround(double(p[2]) * 10000.0)};
        };
        std::unordered_map<PosKey, std::array<double, 3>, PosHash> accum;
        accum.reserve(pose.source.size());
        for (const auto& v : pose.source) {
            auto& sum = accum[quantize(v.position)];
            sum[0] += v.normal[0];
            sum[1] += v.normal[1];
            sum[2] += v.normal[2];
        }
        for (auto& v : pose.source) {
            const auto& sum = accum[quantize(v.position)];
            const double len = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
            if (len > 1e-4) v.smoothNormal = {float(sum[0] / len), float(sum[1] / len), float(sum[2] / len)};
        }
    }
    for (std::size_t key = 0; key < sources.morphs.size(); ++key) {
        const auto [position, normal] = sources.morphs[key];
        if (position >= 0) pose.morphs[key].positions = morphVectors(model, position, pose.source.size());
        if (normal >= 0) pose.morphs[key].normals = morphVectors(model, normal, pose.source.size());
    }
    return pose;
}

int findNodeByName(const tinygltf::Model& model, std::string_view name)
{
    for (std::size_t i = 0; i < model.nodes.size(); ++i)
        if (model.nodes[i].name == name) return int(i);
    return -1;
}

void collectFaceLandmarks(const Scene& scene, const Primitive& result, ActorRig& rig)
{
    const std::size_t srcPrim = result.sharedVertices.value_or(scene.primitives.size());
    const auto& verts = result.sharedVertices ? scene.primitives.at(*result.sharedVertices).vertices : result.vertices;
    rig.faceLandmarks.sourcePrimitive = srcPrim;
    std::unordered_map<std::uint32_t, bool> seen;
    for (const auto vi : result.indices) {
        if (!seen.emplace(vi, true).second) continue;
        const auto& uv = verts[vi].uv;
        if (uv[0] >= 0.40f && uv[0] <= 0.60f && uv[1] >= 0.35f && uv[1] <= 0.62f &&
            rig.faceLandmarks.center.size() < 48)
            rig.faceLandmarks.center.push_back(vi);
        else if (uv[0] >= 0.65f && uv[0] <= 0.85f && uv[1] >= 0.38f && uv[1] <= 0.62f &&
            rig.faceLandmarks.plusU.size() < 48)
            rig.faceLandmarks.plusU.push_back(vi);
        else if (uv[0] >= 0.15f && uv[0] <= 0.35f && uv[1] >= 0.38f && uv[1] <= 0.62f &&
            rig.faceLandmarks.minusU.size() < 48)
            rig.faceLandmarks.minusU.push_back(vi);
    }
}

PoseMesh::Morph loadCompositeMorph(const tinygltf::Model& model, const tinygltf::Mesh& sourceMesh,
    const tinygltf::Primitive& primitive, const std::vector<MorphTerm>& terms, std::size_t vertCount)
{
    PoseMesh::Morph result;
    if (terms.empty() || !sourceMesh.extras.Has("targetNames")) return result;
    const auto& names = sourceMesh.extras.Get("targetNames");
    const auto attribute = [](const auto& attributes, const char* name) {
        const auto found = attributes.find(name);
        return found == attributes.end() ? -1 : found->second;
    };
    for (std::size_t i = 0; i < names.ArrayLen(); ++i) {
        if (i >= primitive.targets.size()) break;
        const auto name = names.Get(int(i)).Get<std::string>();
        float weight = 0.f;
        for (const auto& term : terms)
            if (term.name == name) weight += term.weight;
        if (weight == 0.f) continue;
        const auto& target = primitive.targets[i];
        const int posIdx = attribute(target, "POSITION");
        if (posIdx >= 0) {
            const auto deltas = morphVectors(model, posIdx, vertCount);
            if (result.positions.empty()) result.positions.assign(vertCount, {0.f, 0.f, 0.f});
            for (std::size_t v = 0; v < vertCount; ++v) {
                result.positions[v][0] += deltas[v][0] * weight;
                result.positions[v][1] += deltas[v][1] * weight;
                result.positions[v][2] += deltas[v][2] * weight;
            }
        }
        const int nrmIdx = attribute(target, "NORMAL");
        if (nrmIdx >= 0) {
            const auto deltas = morphVectors(model, nrmIdx, vertCount);
            if (result.normals.empty()) result.normals.assign(vertCount, {0.f, 0.f, 0.f});
            for (std::size_t v = 0; v < vertCount; ++v) {
                result.normals[v][0] += deltas[v][0] * weight;
                result.normals[v][1] += deltas[v][1] * weight;
                result.normals[v][2] += deltas[v][2] * weight;
            }
        }
    }
    return result;
}

void transferHelmetExpressionMorphs(Scene& scene, const std::filesystem::path& assetsDir, ActorRig& rig)
{
    const auto& character = scene.character();
    if (character.helmetUpperMorphs.empty() && character.helmetMouthMorphs.empty()) return;
    if (assetsDir.empty()) return;
    const auto standingGlb = character.standingModelsDir(assetsDir) / character.outfit(scene.outfit()).glbFilename;
    if (!std::filesystem::is_regular_file(standingGlb)) return;

    // Only transfer if a rigged face mesh exists and does not already have helmet expression morphs.
    bool needsTransfer = false;
    for (const auto& pose : rig.meshes) {
        if (!pose.morphs[0].positions.empty() && pose.morphs[8].positions.empty() && pose.morphs[9].positions.empty()) {
            needsTransfer = true;
            break;
        }
    }
    if (!needsTransfer) return;

    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string error, warning;
    const auto bytes = readFile(standingGlb);
    if (!loader.LoadBinaryFromMemory(&model, &error, &warning, bytes.data(), unsigned(bytes.size()))) return;

    struct SourceDelta {
        std::array<float, 2> uv;
        Vector3 upperPos, upperNrm;
        Vector3 mouthPos, mouthNrm;
    };
    struct PosKey {
        std::int64_t x, y, z;
        bool operator==(const PosKey&) const = default;
    };
    struct PosHash {
        std::size_t operator()(const PosKey& k) const noexcept
        {
            std::size_t h = std::hash<std::int64_t>{}(k.x);
            h ^= std::hash<std::int64_t>{}(k.y) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            h ^= std::hash<std::int64_t>{}(k.z) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }
    };
    const auto quantize = [](float x, float y, float z) -> PosKey {
        return {std::llround(double(x) * 2000.0), std::llround(double(y) * 2000.0), std::llround(double(z) * 2000.0)};
    };

    std::unordered_map<PosKey, std::vector<SourceDelta>, PosHash> lookup;
    bool hasUpper = false, hasMouth = false;
    for (const auto& mesh : model.meshes) {
        if (!mesh.extras.Has("targetNames") || mesh.primitives.empty()) continue;
        const auto& prim0 = mesh.primitives.front();
        const auto posIt = prim0.attributes.find("POSITION");
        if (posIt == prim0.attributes.end()) continue;
        const Accessor positions(model, posIt->second);
        const std::size_t vertCount = positions.accessor.count;
        const auto upper = loadCompositeMorph(model, mesh, prim0, character.helmetUpperMorphs, vertCount);
        const auto mouth = loadCompositeMorph(model, mesh, prim0, character.helmetMouthMorphs, vertCount);
        if (upper.positions.empty() && mouth.positions.empty()) continue;
        std::optional<Accessor> uvAcc;
        if (const auto uvIt = prim0.attributes.find("TEXCOORD_0"); uvIt != prim0.attributes.end())
            uvAcc.emplace(model, uvIt->second);

        const auto nonZero = [](const Vector3& v) {
            return v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > 1e-12f;
        };
        for (std::size_t i = 0; i < vertCount; ++i) {
            const Vector3 up = upper.positions.empty() ? Vector3{0, 0, 0} : upper.positions[i];
            const Vector3 un = upper.normals.empty() ? Vector3{0, 0, 0} : upper.normals[i];
            const Vector3 mp = mouth.positions.empty() ? Vector3{0, 0, 0} : mouth.positions[i];
            const Vector3 mn = mouth.normals.empty() ? Vector3{0, 0, 0} : mouth.normals[i];
            if (!nonZero(up) && !nonZero(mp)) continue;
            if (nonZero(up)) hasUpper = true;
            if (nonZero(mp)) hasMouth = true;
            const auto p = positions.floats<3>(i);
            const auto uv = uvAcc ? uvAcc->floats<2>(i) : std::array<float, 2>{0.f, 0.f};
            // Standing raw bind space -> classroom raw bind space is exact 180 deg Y-rotation: (-x, +y, -z).
            lookup[quantize(-p[0], p[1], -p[2])].push_back({
                uv,
                {-up[0], up[1], -up[2]},
                {-un[0], un[1], -un[2]},
                {-mp[0], mp[1], -mp[2]},
                {-mn[0], mn[1], -mn[2]},
            });
        }
        break;
    }
    if (lookup.empty()) return;

    for (auto& pose : rig.meshes) {
        if (pose.morphs[0].positions.empty() || !pose.morphs[8].positions.empty()) continue;
        const std::size_t n = pose.source.size();
        PoseMesh::Morph upper, mouth;
        if (hasUpper) {
            upper.positions.assign(n, {0.f, 0.f, 0.f});
            upper.normals.assign(n, {0.f, 0.f, 0.f});
        }
        if (hasMouth) {
            mouth.positions.assign(n, {0.f, 0.f, 0.f});
            mouth.normals.assign(n, {0.f, 0.f, 0.f});
        }
        std::size_t matched = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const auto& v = pose.source[i];
            const auto it = lookup.find(quantize(v.position[0], v.position[1], v.position[2]));
            if (it == lookup.end()) continue;
            const auto& cands = it->second;
            const SourceDelta* best = &cands.front();
            if (cands.size() > 1) {
                float bestDist = std::numeric_limits<float>::infinity();
                for (const auto& c : cands) {
                    const float du = c.uv[0] - v.uv[0];
                    const float dv = c.uv[1] - v.uv[1];
                    const float d2 = du * du + dv * dv;
                    if (d2 < bestDist) {
                        bestDist = d2;
                        best = &c;
                    }
                }
            }
            if (hasUpper) {
                upper.positions[i] = best->upperPos;
                upper.normals[i] = best->upperNrm;
            }
            if (hasMouth) {
                mouth.positions[i] = best->mouthPos;
                mouth.normals[i] = best->mouthNrm;
            }
            ++matched;
        }
        if (matched > 0) {
            if (hasUpper) pose.morphs[8] = std::move(upper);
            if (hasMouth) pose.morphs[9] = std::move(mouth);
        }
    }
}

void appendNode(Scene& scene, tinygltf::Model& model, const std::filesystem::path& glbPath,
    ActorRig& rig, int nodeIndex, std::vector<std::optional<std::size_t>>& imageRemap,
    bool animated, bool standing, bool unified = false)
{
    const auto& character = scene.character();
    const auto& outfitSpec = character.outfit(scene.outfit());
    const auto& node = model.nodes.at(nodeIndex);
    if (animated && node.name == character.headNodeName) rig.headNode = nodeIndex;
    if (unified) {
        if (node.name == character.cameraNodeName) rig.cameraNode = nodeIndex;
        else if (node.name == "上半身") rig.clsChest = nodeIndex;
        else if (node.name == "上半身2") rig.clsChest2 = nodeIndex;
        else if (node.name == character.headNodeName) rig.clsHead = nodeIndex;
        else if (node.name == "ひざ.L") rig.clsLeftKnee = nodeIndex;
        else if (node.name == "足首.L") rig.clsLeftAnkle = nodeIndex;
        else if (node.name == "ひじ.L") rig.clsLeftElbow = nodeIndex;
        else if (node.name == "手首.L") rig.clsLeftWrist = nodeIndex;
        if (node.name == "艾莲_arm" && node.translation.size() == 3) {
            rig.standingRootOffset = {
                float(node.translation[0]), float(node.translation[1]), float(node.translation[2])};
        }
    }
    if (node.mesh >= 0 && !(unified && character.isClassroomOnlyNode(node.name))) {
        const bool isStaticProp = character.isStaticPropNode(node.name);
        const bool nodeAnimated = animated && (!unified || !isStaticProp);
        const bool seatedOnly = unified && character.isSeatedOnlyNode(node.name);
        int weightNode = -1;
        if (unified && !character.morphHostMeshName.empty() && node.name == character.morphHostMeshName)
            weightNode = findNodeByName(model, character.morphWeightsNodeName);
        const auto& sourceMesh = model.meshes.at(node.mesh);
        const auto face = faceTargets(character, sourceMesh);
        // A standing or unified GLB can draw several materials from the same skinned vertex stream.
        std::vector<std::pair<PoseSources, std::size_t>> streams;
        for (const auto& mesh : sourceMesh.primitives) {
            if (mesh.mode != TINYGLTF_MODE_TRIANGLES)
                throw std::runtime_error("Character primitives must be triangles");
            Primitive result;
            result.animated = nodeAnimated;
            result.seatedOnly = seatedOnly;
            const auto sources = poseSources(mesh, node.skin >= 0, face);
            const auto existing = std::find_if(streams.begin(), streams.end(), [&](const auto& stream) {
                return stream.first == sources;
            });
            if (existing != streams.end()) {
                result.sharedVertices = existing->second;
            } else {
                auto pose = readPoseMesh(model, rig, sources, scene.primitives.size(), nodeIndex, node.skin);
                pose.weightNode = weightNode;
                if (nodeAnimated && !character.helmetUpperMorphs.empty())
                    pose.morphs[8] = loadCompositeMorph(model, sourceMesh, mesh, character.helmetUpperMorphs, pose.source.size());
                if (nodeAnimated && !character.helmetMouthMorphs.empty())
                    pose.morphs[9] = loadCompositeMorph(model, sourceMesh, mesh, character.helmetMouthMorphs, pose.source.size());
                bakeVertices(pose, rig.world, rig.skins, result);
                if (standing || (unified && nodeAnimated)) streams.emplace_back(sources, scene.primitives.size());
                if (nodeAnimated) rig.meshes.push_back(std::move(pose));
            }
            if (mesh.indices >= 0) {
                const Accessor indices(model, mesh.indices);
                for (std::size_t i = 0; i < indices.accessor.count; ++i) result.indices.push_back(indices.integer(i));
            } else {
                const auto count = model.accessors.at(sources.position).count;
                for (std::uint32_t i = 0; i < count; ++i) result.indices.push_back(i);
            }
            if (mesh.material >= 0) {
                const auto& material = model.materials.at(mesh.material);
                const auto& pbr = material.pbrMetallicRoughness;
                for (std::size_t i = 0; i < 4; ++i) result.material.color[i] = float(pbr.baseColorFactor.at(i));
                if (material.extras.Has("surface"))
                    result.material.isCharacter = material.extras.Get("surface").GetNumberAsInt() == 2;
                else if (standing)
                    result.material.isCharacter = true;
                const auto texture = pbr.baseColorTexture.index;
                if (texture >= 0) {
                    const auto source = model.textures.at(texture).source;
                    if (source >= 0) {
                        auto& mapped = imageRemap.at(std::size_t(source));
                        if (!mapped) {
                            auto& img = model.images.at(std::size_t(source));
                            if (img.component != 4 || img.bits != 8)
                                throw std::runtime_error("Expected an RGBA8 texture in " + glbPath.string());
                            mapped = scene.images.size();
                            scene.images.push_back({img.width, img.height, std::move(img.image)});
                        }
                        result.material.image = *mapped;
                    }
                }
                if (material.alphaMode == "MASK") result.material.alpha = AlphaMode::mask;
                if (material.alphaMode == "BLEND") result.material.alpha = AlphaMode::blend;
                result.material.cutoff = float(material.alphaCutoff);

                std::string_view name = material.name;
                if (name.starts_with("Studio ")) name.remove_prefix(7);
                if (!outfitSpec.stockingMaterial.empty())
                    result.material.stockings = name == outfitSpec.stockingMaterial;
                if (!outfitSpec.helmetHiddenMaterial.empty() &&
                    (name == outfitSpec.helmetHiddenMaterial ||
                     (name.starts_with(outfitSpec.helmetHiddenMaterial) &&
                      name.size() > outfitSpec.helmetHiddenMaterial.size() &&
                      name[outfitSpec.helmetHiddenMaterial.size()] == '.')))
                    result.hiddenByHelmet = true;
                if (nodeAnimated && !standing && !outfitSpec.seatedRibbonMaterial.empty() &&
                    material.name == outfitSpec.seatedRibbonMaterial)
                    rig.seatedRibbon = scene.primitives.size();

                if (const auto* rule = character.findMaterialRule(scene.outfit(), name)) {
                    if (rule->forceAlphaBlendWhenExactName && material.name == name)
                        result.material.alpha = AlphaMode::blend;
                    if (nodeAnimated) {
                        result.material.zzzKind = rule->zzzKind;
                        result.material.zzzAtlas = rule->zzzAtlas;
                        result.material.outlineScale = rule->outlineScale;
                        result.material.skipWhenZzz = rule->skipWhenZzz;
                        if (rule->faceLandmarkSource && !rig.faceLandmarks.sourcePrimitive)
                            collectFaceLandmarks(scene, result, rig);
                    }
                }
            }
            if (!character.backrestNodeName.empty() && node.name == character.backrestNodeName)
                rig.backrest = result.sharedVertices ? scene.primitives.at(*result.sharedVertices).bounds : result.bounds;
            scene.primitives.push_back(std::move(result));
        }
    }
    for (int child : node.children) appendNode(scene, model, glbPath, rig, child, imageRemap, animated, standing, unified);
}

std::optional<Bounds> appendGlb(Scene& scene, const std::filesystem::path& path, ActorRig* animated,
    bool standing = false, bool unified = false)
{
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string error, warning;
    const auto bytes = readFile(path);
    if (!loader.LoadBinaryFromMemory(&model, &error, &warning, bytes.data(), unsigned(bytes.size())))
        throw std::runtime_error("Could not read " + path.string() + ": " + error);
    std::vector<std::optional<std::size_t>> imageRemap(model.images.size());
    const auto& roots = model.scenes.at(std::max(model.defaultScene, 0)).nodes;
    ActorRig staticPose;
    auto& rig = animated ? *animated : staticPose;
    rig.world.resize(model.nodes.size(), XMMatrixIdentity());
    rig.skins = loadSkins(model);
    for (int node : roots) collectPose(model, rig.nodes, node, -1);
    rig.updateTransforms([](const PoseNode& node) { return node.rest; });
    if (standing || unified) {
        rig.motionLocal.resize(model.nodes.size());
        rig.rest.resize(model.nodes.size(), {XMVectorZero(), XMQuaternionIdentity(), XMVectorSplatOne()});
        for (const auto& node : rig.nodes) {
            auto& rest = rig.rest.at(node.index);
            if (!XMMatrixDecompose(&rest.scale, &rest.rotation, &rest.translation, node.rest))
                throw std::runtime_error("Could not decompose a rig transform");
        }
    }
    const auto& character = scene.character();
    if (standing) {
        rig.springs.load(model, rig.world, character.outfit(scene.outfit()));
        rig.standingIdles.clear();
        rig.standingIdles.reserve(character.standingIdles.size());
        for (const auto& idle : character.standingIdles)
            rig.standingIdles.push_back(loadClip(model, idle.clipName));
        rig.pickupMotion = loadClip(model, character.pickupClipName);
    } else if (unified) {
        rig.seatTransition = loadClip(model, character.classroomTransitionClip);
    }
    for (int node : roots) appendNode(scene, model, path, rig, node, imageRemap, animated != nullptr, standing, unified);
    return rig.backrest;
}

std::filesystem::path findWatermelonHelmetGlb(const CharacterSpec& character, const std::filesystem::path& assetsDir,
    const std::filesystem::path& unifiedAssets)
{
    if (character.watermelonHelmetGlb.empty()) return {};
    if (!assetsDir.empty()) {
        const auto p = character.accessoriesModelsDir(assetsDir) / character.watermelonHelmetGlb;
        if (std::filesystem::is_regular_file(p)) return p;
    }
    if (!unifiedAssets.empty()) {
        const auto p = unifiedAssets.parent_path() / "accessories" / character.watermelonHelmetGlb;
        if (std::filesystem::is_regular_file(p)) return p;
    }
    return {};
}

float measureHeadScale(const Scene& scene, const ActorRig& rig)
{
    if (rig.headNode < 0 || std::size_t(rig.headNode) >= rig.world.size()) return 1.f;
    const XMMATRIX headInv = XMMatrixInverse(nullptr, rig.world.at(rig.headNode));
    float minX = std::numeric_limits<float>::infinity();
    float maxX = -std::numeric_limits<float>::infinity();
    for (const auto& primitive : scene.primitives) {
        if (primitive.material.zzzKind != ZzzKind::face) continue;
        const auto& verts = primitive.sharedVertices ? scene.primitives.at(*primitive.sharedVertices).vertices : primitive.vertices;
        for (const auto vi : primitive.indices) {
            const auto& p = verts[vi].position;
            const XMVECTOR lp = XMVector3TransformCoord(XMVectorSet(p[0], p[1], p[2], 1.f), headInv);
            const float x = XMVectorGetX(lp);
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
        }
        break;
    }
    if (!std::isfinite(minX) || maxX <= minX) return 1.f;
    constexpr float schoolFaceWidth = 0.1554f;
    return std::clamp((maxX - minX) / schoolFaceWidth, 0.85f, 1.15f);
}

void computeQuantizedSmoothNormals(std::vector<Vertex>& vertices)
{
    struct PosKey {
        std::int64_t x, y, z;
        bool operator==(const PosKey&) const = default;
    };
    struct PosHash {
        std::size_t operator()(const PosKey& k) const noexcept
        {
            std::size_t h = std::hash<std::int64_t>{}(k.x);
            h ^= std::hash<std::int64_t>{}(k.y) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            h ^= std::hash<std::int64_t>{}(k.z) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }
    };
    const auto quantize = [](const std::array<float, 3>& p) -> PosKey {
        return {std::llround(double(p[0]) * 10000.0), std::llround(double(p[1]) * 10000.0),
            std::llround(double(p[2]) * 10000.0)};
    };
    std::unordered_map<PosKey, std::array<double, 3>, PosHash> accum;
    accum.reserve(vertices.size());
    for (const auto& v : vertices) {
        auto& sum = accum[quantize(v.position)];
        sum[0] += v.normal[0];
        sum[1] += v.normal[1];
        sum[2] += v.normal[2];
    }
    for (auto& v : vertices) {
        const auto& sum = accum[quantize(v.position)];
        const double len = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
        if (len > 1e-4) v.smoothNormal = {float(sum[0] / len), float(sum[1] / len), float(sum[2] / len)};
    }
}

void appendWatermelonHelmet(Scene& scene, const std::filesystem::path& assetsDir,
    const std::filesystem::path& unifiedAssets, ActorRig& rig, bool standing, bool unified)
{
    if (rig.headNode < 0) return;
    const auto glbPath = findWatermelonHelmetGlb(scene.character(), assetsDir, unifiedAssets);
    if (glbPath.empty()) return;

    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string error, warning;
    const auto bytes = readFile(glbPath);
    if (!loader.LoadBinaryFromMemory(&model, &error, &warning, bytes.data(), unsigned(bytes.size())))
        throw std::runtime_error("Could not read " + glbPath.string() + ": " + error);

    const float scale = measureHeadScale(scene, rig);
    // Canonical head space (+X=char left, +Y=up, +Z=forward) -> head bone local space.
    XMMATRIX axisMap = XMMatrixIdentity();
    if (standing) axisMap = XMMatrixRotationY(XM_PI);
    else if (unified) axisMap = XMMatrixRotationX(-XM_PIDIV2);
    const XMMATRIX canonicalToHead = XMMatrixScaling(scale, scale, scale) * axisMap;

    std::vector<std::optional<std::size_t>> imageRemap(model.images.size());
    for (const auto& node : model.nodes) {
        if (node.mesh < 0) continue;
        const auto& sourceMesh = model.meshes.at(node.mesh);
        for (const auto& mesh : sourceMesh.primitives) {
            if (mesh.mode != TINYGLTF_MODE_TRIANGLES) continue;
            const auto sources = poseSources(mesh, false, {-1, -1, -1, -1, -1, -1, -1, -1});
            PoseMesh pose = readPoseMesh(model, rig, sources, scene.primitives.size(), rig.headNode, -1);
            for (auto& v : pose.source) {
                XMFLOAT3 p, n;
                XMStoreFloat3(&p, XMVector3TransformCoord(XMVectorSet(v.position[0], v.position[1], v.position[2], 1.f), canonicalToHead));
                XMStoreFloat3(&n, XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(v.normal[0], v.normal[1], v.normal[2], 0.f), axisMap)));
                v.position = {p.x, p.y, p.z};
                v.normal = {n.x, n.y, n.z};
                v.smoothNormal = v.normal;
            }
            computeQuantizedSmoothNormals(pose.source);

            Primitive result;
            result.animated = true;
            result.watermelonHelmet = true;
            result.material.isCharacter = true;
            result.material.zzzKind = ZzzKind::accessory;
            result.material.outlineScale = 0.88f;
            if (mesh.indices >= 0) {
                const Accessor indices(model, mesh.indices);
                for (std::size_t i = 0; i < indices.accessor.count; ++i) result.indices.push_back(indices.integer(i));
            } else {
                const auto count = model.accessors.at(sources.position).count;
                for (std::uint32_t i = 0; i < count; ++i) result.indices.push_back(i);
            }
            if (mesh.material >= 0) {
                const auto& material = model.materials.at(mesh.material);
                const auto& pbr = material.pbrMetallicRoughness;
                for (std::size_t i = 0; i < 4; ++i) result.material.color[i] = float(pbr.baseColorFactor.at(i));
                const auto texture = pbr.baseColorTexture.index;
                if (texture >= 0) {
                    const auto source = model.textures.at(texture).source;
                    if (source >= 0) {
                        auto& mapped = imageRemap.at(std::size_t(source));
                        if (!mapped) {
                            auto& img = model.images.at(std::size_t(source));
                            if (img.component != 4 || img.bits != 8)
                                throw std::runtime_error("Expected an RGBA8 texture in " + glbPath.string());
                            mapped = scene.images.size();
                            scene.images.push_back({img.width, img.height, std::move(img.image)});
                        }
                        result.material.image = *mapped;
                    }
                }
            }
            bakeVertices(pose, rig.world, rig.skins, result);
            rig.meshes.push_back(std::move(pose));
            scene.primitives.push_back(std::move(result));
        }
    }
}

PixelImage solidPixel(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a)
{
    return {1, 1, {r, g, b, a}};
}

std::filesystem::path findZzzFile(const std::vector<std::filesystem::path>& roots, std::string_view file)
{
    if (file.empty()) return {};
    for (const auto& root : roots) {
        if (root.empty()) continue;
        const auto candidate = root / file;
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

void loadZzzMaps(Scene& scene, const std::filesystem::path& assetsDir, const std::filesystem::path& classroomAssets)
{
    const auto& character = scene.character();
    const auto& outfitSpec = character.outfit(scene.outfit());
    const std::string folder(outfitSpec.id);

    std::vector<std::filesystem::path> roots;
    if (!classroomAssets.empty()) {
        roots.push_back(classroomAssets / "textures" / folder);
        roots.push_back(classroomAssets / "textures" / "shared");
    }
    if (!assetsDir.empty()) {
        const auto textures = character.texturesDir(assetsDir);
        roots.push_back(textures / folder);
        roots.push_back(textures / "shared");
        roots.push_back(textures);
    }

    auto& zzz = scene.zzzMaps;
    zzz.matcapSocks = scene.stockingMaps[3];
    zzz.faceLightmap = solidPixel(128, 128, 0, 255);
    zzz.matcapMetal = solidPixel(128, 128, 128, 255);
    for (auto& b : zzz.body) {
        b.normal = solidPixel(128, 128, 128, 255);
        b.material = solidPixel(255, 0, 0, 255);
        b.aux = solidPixel(255, 128, 0, 255);
    }
    // Always populate Body_2 (atlas 1) from stockingMaps as baseline.
    zzz.body[1].aux = scene.stockingMaps[0];
    zzz.body[1].material = scene.stockingMaps[1];
    zzz.body[1].normal = scene.stockingMaps[2];

    const auto loadOpt = [&](std::string_view file, PixelImage& target) -> bool {
        const auto p = findZzzFile(roots, file);
        if (p.empty()) return false;
        target = readPng(p);
        return true;
    };

    bool ok = loadOpt(character.faceLightmapFilename, zzz.faceLightmap);
    loadOpt(character.metalMatcapFilename, zzz.matcapMetal);
    for (std::size_t i = 0; i < outfitSpec.bodyMaps.size(); ++i) {
        const auto& set = outfitSpec.bodyMaps[i];
        if (set.normal.empty() && set.material.empty() && set.aux.empty()) continue;
        const bool nOk = loadOpt(set.normal, zzz.body[i].normal);
        const bool mOk = loadOpt(set.material, zzz.body[i].material);
        const bool aOk = loadOpt(set.aux, zzz.body[i].aux);
        if (set.required) ok &= (nOk && mOk && aOk);
    }
    zzz.hasFullMaps = ok;
}
} // namespace

Scene loadCharacterScene(const CharacterSpec& character, const std::filesystem::path& assetsDir,
    std::size_t outfit, const std::filesystem::path& standingAssets)
{
    Scene result;
    const auto& outfitSpec = character.outfit(outfit);
    const auto seatedDir = character.seatedModelsDir(assetsDir);
    result.character_ = &character;
    result.outfit_ = outfit < character.outfits.size() ? outfit : character.defaultOutfitIndex;
    result.rig_ = std::make_unique<ActorRig>();
    const std::string folder(outfitSpec.id);
    const bool standing = !standingAssets.empty();
    // The VRM 0.x standing source faces -Z. The seated export faces +Z.
    if (standing) result.rig_->root = XMMatrixRotationY(XM_PI);
    appendGlb(result, (standing ? standingAssets : seatedDir) / outfitSpec.glbFilename, result.rig_.get(), standing);
    appendWatermelonHelmet(result, assetsDir, {}, *result.rig_, standing, false);
    if (standing) {
        result.standingBounds_ = result.rig_->measureStanding(result.primitives);
        result.animateStanding(0, {}, {}, false);
    } else {
        if (!character.seatedPropsGlb.empty())
            result.rig_->backrest = appendGlb(result, seatedDir / character.seatedPropsGlb, nullptr);
        if (result.rig_->seatedRibbon && result.rig_->backrest) result.animateSeated(0);
    }
    if (!outfitSpec.stockingMaterial.empty() &&
        std::none_of(result.primitives.begin(), result.primitives.end(),
            [](const Primitive& primitive) { return primitive.material.stockings; }))
        throw std::runtime_error(folder + " stocking material is missing");
    const auto maps = character.texturesDir(assetsDir) / "stockings";
    const auto stockings = maps / folder;
    result.stockingMaps = {readPng(stockings / "A.png"), readPng(stockings / "M.png"),
        readPng(stockings / "N.png"), readPng(maps / "MatCap.png")};
    loadZzzMaps(result, assetsDir, {});
    return result;
}

bool hasUnifiedAssets(const CharacterSpec& character, const std::filesystem::path& directory)
{
    bool allOutfits = !character.outfits.empty();
    for (const auto& outfit : character.outfits)
        allOutfits &= std::filesystem::is_regular_file(directory / outfit.glbFilename);
    return allOutfits || std::filesystem::is_regular_file(directory / "Classroom.glb");
}

Scene loadUnifiedScene(const CharacterSpec& character, const std::filesystem::path& unifiedAssets,
    std::size_t outfit, const std::filesystem::path& assetsDir)
{
    Scene result;
    const auto& outfitSpec = character.outfit(outfit);
    result.character_ = &character;
    result.outfit_ = outfit < character.outfits.size() ? outfit : character.defaultOutfitIndex;
    result.rig_ = std::make_unique<ActorRig>();
    result.unifiedCamera_.emplace();
    const std::string folder(outfitSpec.id);
    auto glb = unifiedAssets / outfitSpec.glbFilename;
    if (!std::filesystem::is_regular_file(glb)) glb = unifiedAssets / "Classroom.glb";
    appendGlb(result, glb, result.rig_.get(), false, true);
    transferHelmetExpressionMorphs(result, assetsDir, *result.rig_);
    appendWatermelonHelmet(result, assetsDir, unifiedAssets, *result.rig_, false, true);
    result.standingRootOffset_ = result.rig_->standingRootOffset;
    if (!outfitSpec.stockingMaterial.empty() &&
        std::none_of(result.primitives.begin(), result.primitives.end(),
            [](const Primitive& primitive) { return primitive.material.stockings; }))
        throw std::runtime_error(folder + " unified stocking material is missing");
    auto maps = unifiedAssets / "Stockings";
    if (!std::filesystem::is_regular_file(maps / folder / "A.png") && !assetsDir.empty())
        maps = character.texturesDir(assetsDir) / "stockings";
    const auto stockings = maps / folder;
    result.stockingMaps = {readPng(stockings / "A.png"), readPng(stockings / "M.png"),
        readPng(stockings / "N.png"), readPng(maps / "MatCap.png")};
    loadZzzMaps(result, assetsDir, unifiedAssets);
    result.standingBounds_ = result.rig_->measureUnifiedAvatar(result.primitives);
    result.animateSeatTransition(0, 0);
    return result;
}

PixelImage readPng(const std::filesystem::path& path)
{
    const auto bytes = readFile(path);
    PixelImage image;
    std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(bytes.data(), int(bytes.size()), &image.width, &image.height, nullptr, 4),
        stbi_image_free);
    if (!pixels) throw std::runtime_error("Invalid PNG: " + path.string());
    image.rgba.assign(pixels.get(), pixels.get() + std::size_t(image.width) * image.height * 4);
    return image;
}

void writePng(const std::filesystem::path& path, const PixelImage& image)
{
    std::ofstream stream(path, std::ios::binary);
    if (!stream || !stbi_write_png_to_func(
        [](void* context, void* bytes, int size) {
            static_cast<std::ofstream*>(context)->write(static_cast<const char*>(bytes), size);
        }, &stream, image.width, image.height, 4, image.rgba.data(), image.width * 4) || !stream)
        throw std::runtime_error("Could not write " + path.string());
}

} // namespace zzz
