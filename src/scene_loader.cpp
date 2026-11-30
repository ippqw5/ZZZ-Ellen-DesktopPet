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

void appendNode(Scene& scene, const tinygltf::Model& model, ActorRig& rig, int nodeIndex,
    std::size_t imageOffset, bool animated, bool standing, bool classroom = false)
{
    const auto& character = scene.character();
    const auto& outfitSpec = character.outfit(scene.outfit());
    const auto& node = model.nodes.at(nodeIndex);
    if (animated && node.name == character.headNodeName) rig.headNode = nodeIndex;
    if (classroom) {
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
    if (node.mesh >= 0) {
        const bool isStaticProp = character.isStaticPropNode(node.name);
        const bool nodeAnimated = animated && (!classroom || !isStaticProp);
        const bool classroomOnly = classroom && character.isClassroomOnlyNode(node.name);
        const bool seatedOnly = classroom && character.isSeatedOnlyNode(node.name);
        int weightNode = -1;
        if (classroom) {
            if (!character.morphHostMeshName.empty() && node.name == character.morphHostMeshName)
                weightNode = findNodeByName(model, character.morphWeightsNodeName);
            else if (!character.classroomOnlyPrefix.empty() && node.name.starts_with(character.classroomOnlyPrefix))
                weightNode = findNodeByName(model, node.name + "_Weights");
        }
        const auto& sourceMesh = model.meshes.at(node.mesh);
        const auto face = faceTargets(character, sourceMesh);
        // A standing or classroom GLB can draw several materials from the same skinned vertex stream.
        std::vector<std::pair<PoseSources, std::size_t>> streams;
        for (const auto& mesh : sourceMesh.primitives) {
            if (mesh.mode != TINYGLTF_MODE_TRIANGLES)
                throw std::runtime_error("Character primitives must be triangles");
            Primitive result;
            result.animated = nodeAnimated;
            result.classroomOnly = classroomOnly;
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
                bakeVertices(pose, rig.world, rig.skins, result);
                if (standing || (classroom && nodeAnimated)) streams.emplace_back(sources, scene.primitives.size());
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
                result.material.roughness = float(pbr.roughnessFactor);
                result.material.metallic = float(pbr.metallicFactor);
                if (material.extras.Has("surface"))
                    result.material.surface = ClassroomSurface(material.extras.Get("surface").GetNumberAsInt());
                else if (standing)
                    result.material.surface = ClassroomSurface::character;
                if (material.extras.Has("emission"))
                    result.material.emission = float(material.extras.Get("emission").GetNumberAsDouble());
                const auto texture = pbr.baseColorTexture.index;
                if (texture >= 0) {
                    const auto source = model.textures.at(texture).source;
                    if (source >= 0) result.material.image = imageOffset + source;
                }
                if (material.alphaMode == "MASK") result.material.alpha = AlphaMode::mask;
                if (material.alphaMode == "BLEND") result.material.alpha = AlphaMode::blend;
                result.material.cutoff = float(material.alphaCutoff);

                std::string_view name = material.name;
                if (name.starts_with("Studio ")) name.remove_prefix(7);
                if (!outfitSpec.stockingMaterial.empty())
                    result.material.stockings = name == outfitSpec.stockingMaterial;
                if (nodeAnimated && !standing && !outfitSpec.seatedRibbonMaterial.empty() &&
                    material.name == outfitSpec.seatedRibbonMaterial)
                    rig.seatedRibbon = scene.primitives.size();

                if (const auto* rule = character.findMaterialRule(scene.outfit(), name)) {
                    if (rule->forceAlphaBlendWhenExactName && material.name == name)
                        result.material.alpha = AlphaMode::blend;
                    if (nodeAnimated && !classroomOnly) {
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
    for (int child : node.children) appendNode(scene, model, rig, child, imageOffset, animated, standing, classroom);
}

std::optional<Bounds> appendGlb(Scene& scene, const std::filesystem::path& path, ActorRig* animated,
    bool standing = false, bool classroom = false)
{
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string error, warning;
    const auto bytes = readFile(path);
    if (!loader.LoadBinaryFromMemory(&model, &error, &warning, bytes.data(), unsigned(bytes.size())))
        throw std::runtime_error("Could not read " + path.string() + ": " + error);
    const auto firstImage = scene.images.size();
    for (auto& image : model.images) {
        if (image.component != 4 || image.bits != 8)
            throw std::runtime_error("Expected an RGBA8 texture in " + path.string());
        scene.images.push_back({image.width, image.height, std::move(image.image)});
    }
    const auto& roots = model.scenes.at(std::max(model.defaultScene, 0)).nodes;
    ActorRig staticPose;
    auto& rig = animated ? *animated : staticPose;
    rig.world.resize(model.nodes.size(), XMMatrixIdentity());
    rig.skins = loadSkins(model);
    for (int node : roots) collectPose(model, rig.nodes, node, -1);
    rig.updateTransforms([](const PoseNode& node) { return node.rest; });
    if (standing || classroom) {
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
    } else if (classroom) {
        rig.classroomTransition = loadClip(model, character.classroomTransitionClip);
        rig.classroomBreeze = loadClip(model, character.classroomBreezeClip);
    }
    for (int node : roots) appendNode(scene, model, rig, node, firstImage, animated != nullptr, standing, classroom);
    return rig.backrest;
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

bool hasClassroomAssets(const CharacterSpec& character, const std::filesystem::path& directory)
{
    bool allOutfits = !character.outfits.empty();
    for (const auto& outfit : character.outfits)
        allOutfits &= std::filesystem::is_regular_file(directory / outfit.glbFilename);
    return allOutfits || std::filesystem::is_regular_file(directory / "Classroom.glb");
}

Scene loadClassroomScene(const CharacterSpec& character, const std::filesystem::path& classroomAssets,
    std::size_t outfit, const std::filesystem::path& assetsDir)
{
    Scene result;
    const auto& outfitSpec = character.outfit(outfit);
    result.character_ = &character;
    result.outfit_ = outfit < character.outfits.size() ? outfit : character.defaultOutfitIndex;
    result.rig_ = std::make_unique<ActorRig>();
    result.classroomCamera_.emplace();
    const std::string folder(outfitSpec.id);
    auto glb = classroomAssets / outfitSpec.glbFilename;
    if (!std::filesystem::is_regular_file(glb)) glb = classroomAssets / "Classroom.glb";
    appendGlb(result, glb, result.rig_.get(), false, true);
    result.standingRootOffset_ = result.rig_->standingRootOffset;
    if (!outfitSpec.stockingMaterial.empty() &&
        std::none_of(result.primitives.begin(), result.primitives.end(),
            [](const Primitive& primitive) { return primitive.material.stockings; }))
        throw std::runtime_error(folder + " classroom stocking material is missing");
    auto maps = classroomAssets / "Stockings";
    if (!std::filesystem::is_regular_file(maps / folder / "A.png") && !assetsDir.empty())
        maps = character.texturesDir(assetsDir) / "stockings";
    const auto stockings = maps / folder;
    result.stockingMaps = {readPng(stockings / "A.png"), readPng(stockings / "M.png"),
        readPng(stockings / "N.png"), readPng(maps / "MatCap.png")};
    loadZzzMaps(result, assetsDir, classroomAssets);
    result.standingBounds_ = result.rig_->measureClassroomAvatar(result.primitives);
    result.animateClassroom(0, 0);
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
