#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zzz {

enum class ZzzKind : std::uint8_t { none = 0, face = 1, eye = 2, eyeDetail = 3, body = 4, accessory = 5 };
enum class VoiceTrigger { head, drag, place, campus, relaxed, thinking, curious };

struct MaterialRule {
    std::string_view name;
    ZzzKind zzzKind = ZzzKind::none;
    std::uint8_t zzzAtlas = 0;
    float outlineScale = 0.0f;
    bool skipWhenZzz = false;
    bool forceAlphaBlendWhenExactName = false;
    bool faceLandmarkSource = false;
};

struct RearSkirtWeight {
    std::string_view groupName;
    float weight = 0.0f;
};

struct MorphTerm {
    std::string_view name;
    float weight = 0.0f;
};

struct ZzzAtlasFileSet {
    std::string_view normal;
    std::string_view material;
    std::string_view aux;
    bool required = false;
};

struct OutfitSpec {
    std::string_view id;
    std::string_view displayNameUtf8;
    std::wstring_view menuLabel;
    std::string_view glbFilename;

    std::string_view stockingMaterial;
    float stockingShaderVariant = 0.0f;
    std::string_view seatedRibbonMaterial;
    std::string_view helmetHiddenMaterial;
    std::vector<MaterialRule> materialRules;

    float springPickupMargin = 0.02f;
    std::vector<RearSkirtWeight> rearSkirtWeights;

    std::array<ZzzAtlasFileSet, 3> bodyMaps{};
};

struct StandingIdleSpec {
    std::string_view clipName;
    std::wstring_view menuLabel;
    VoiceTrigger voiceTrigger = VoiceTrigger::campus;
};

struct CharacterSpec {
    std::string_view id;
    std::string_view displayNameUtf8;
    std::wstring_view displayNameWide;
    std::wstring_view windowTitle;
    std::wstring_view settingsTitle;
    std::wstring_view chatTitle;

    std::string_view profileDirName;
    std::string_view seatedPropsGlb;
    std::string_view watermelonHelmetGlb;
    std::string_view faceLightmapFilename;
    std::string_view metalMatcapFilename;

    std::filesystem::path assetRoot(const std::filesystem::path& assetsDir) const { return assetsDir / id; }
    std::filesystem::path seatedModelsDir(const std::filesystem::path& assetsDir) const { return assetRoot(assetsDir) / "models" / "seated"; }
    std::filesystem::path standingModelsDir(const std::filesystem::path& assetsDir) const { return assetRoot(assetsDir) / "models" / "standing"; }
    std::filesystem::path classroomModelsDir(const std::filesystem::path& assetsDir) const { return assetRoot(assetsDir) / "models" / "classroom"; }
    std::filesystem::path accessoriesModelsDir(const std::filesystem::path& assetsDir) const { return assetRoot(assetsDir) / "models" / "accessories"; }
    std::filesystem::path texturesDir(const std::filesystem::path& assetsDir) const { return assetRoot(assetsDir) / "textures"; }
    std::filesystem::path voicesDir(const std::filesystem::path& assetsDir) const { return assetRoot(assetsDir) / "voices"; }

    std::string_view headNodeName;
    std::string_view cameraNodeName;
    std::string_view backrestNodeName;
    std::string_view morphHostMeshName;
    std::string_view morphWeightsNodeName;
    std::vector<std::string_view> staticPropNodes;
    std::vector<std::string_view> seatedOnlyNodes;
    std::vector<std::string_view> classroomOnlyExactNodes;
    std::string_view classroomOnlyPrefix;

    std::vector<StandingIdleSpec> standingIdles;
    std::string_view pickupClipName;
    std::string_view classroomTransitionClip;

    std::array<std::string_view, 8> canonicalMorphs{};
    std::array<std::string_view, 8> vrmMorphs{};
    std::array<std::string_view, 8> altSeatedMorphs{};
    std::vector<MorphTerm> helmetUpperMorphs;
    std::vector<MorphTerm> helmetMouthMorphs;

    std::vector<OutfitSpec> outfits;
    std::size_t defaultOutfitIndex = 0;

    std::optional<std::size_t> findOutfitIndex(std::string_view outfitId) const;
    std::optional<std::size_t> findOutfitIndexWide(std::wstring_view outfitId) const;
    const OutfitSpec& outfit(std::size_t index) const;
    const MaterialRule* findMaterialRule(std::size_t outfitIndex, std::string_view materialName) const;
    std::string availableOutfitsList() const;
    bool isStaticPropNode(std::string_view nodeName) const;
    bool isSeatedOnlyNode(std::string_view nodeName) const;
    bool isClassroomOnlyNode(std::string_view nodeName) const;
};

const CharacterSpec& ellenCharacter();
const CharacterSpec& defaultCharacter();
const CharacterSpec* findCharacter(std::string_view id);
const CharacterSpec* findCharacterWide(std::wstring_view id);
const std::vector<const CharacterSpec*>& allCharacters();
std::string availableCharactersList();

} // namespace zzz
