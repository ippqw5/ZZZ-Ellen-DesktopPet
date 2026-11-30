#pragma once

#include "character.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace zzz {
struct PixelImage {
    int width = 1, height = 1;
    std::vector<std::uint8_t> rgba{255, 255, 255, 255};
};

struct Vertex {
    std::array<float, 3> position;
    std::array<float, 3> normal;
    std::array<float, 3> smoothNormal;
    std::array<float, 2> uv;
};

enum class AlphaMode { opaque, mask, blend };
enum class ClassroomSurface : std::uint8_t { none, room, character, curtain, windowFrame, skyGlass };

struct Material {
    std::array<float, 4> color{1, 1, 1, 1};
    std::size_t image = 0;
    AlphaMode alpha = AlphaMode::opaque;
    float cutoff = 0.5f;
    bool stockings = false;
    ClassroomSurface surface = ClassroomSurface::none;
    float roughness = 0.5f;
    float metallic = 0.0f;
    float emission = 0.0f;
    ZzzKind zzzKind = ZzzKind::none;
    std::uint8_t zzzAtlas = 0;
    float outlineScale = 0.0f;
    bool skipWhenZzz = false;
};

struct ZzzBodyMaps {
    PixelImage normal;
    PixelImage material;
    PixelImage aux;
};

struct ZzzMaps {
    PixelImage faceLightmap;
    PixelImage matcapSocks;
    PixelImage matcapMetal;
    std::array<ZzzBodyMaps, 3> body;
    bool hasFullMaps = false;
};

struct HeadAxes {
    std::array<float, 3> forward{0.f, 0.f, 1.f};
    std::array<float, 3> right{1.f, 0.f, 0.f};
};

struct ClassroomCamera {
    std::array<float, 3> position{-1.08414f, 1.25f, 3.36858f};
    std::array<float, 3> right{1, 0, 0};
    std::array<float, 3> up{0, 1, 0};
    std::array<float, 3> forward{0, 0, -1};
    float focalBySensorWidth = 2.1671789f;
    float referenceAspect = 1600.f / 1066.f;
};

struct Bounds {
    std::array<float, 3> minimum, maximum;
};

struct StandingBounds {
    Bounds world, idle, pickup;
};

struct Primitive {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    Material material;
    Bounds bounds{};
    bool animated = false;
    bool classroomOnly = false;
    bool seatedOnly = false;
    std::optional<std::size_t> sharedVertices;
};

struct ManualIdle {
    std::size_t slot;
    double started;
};

struct PickupMotion {
    double clipStart = 0, transitionStart = 0;
    float initialWeight = 0;
    bool held = false;

    float weight(double seconds) const;
    void setHeld(double seconds, bool next);
};

using MouthPose = std::array<float, 5>; // A, I, U, E, O

struct HeadTarget {
    std::array<float, 3> center;
    float radius;
};

struct SpringSummary {
    std::size_t groups, colliders;
    unsigned contacts;
    float skirtMargin;
};

struct ActorRig;

struct Scene {
    Scene();
    ~Scene();
    Scene(Scene&&) noexcept;
    Scene& operator=(Scene&&) noexcept;

    static constexpr double classroomTransitionDuration = 109.0 / 30.0;
    void animateSeated(double seconds, const MouthPose& mouth = {});
    void animateStanding(double seconds, const PickupMotion& pickup = {},
        const MouthPose& mouth = {}, bool springs = true, std::optional<ManualIdle> manual = std::nullopt,
        std::optional<double> idleSeconds = std::nullopt);
    void animateClassroom(double transitionSeconds, double curtainSeconds, const MouthPose& mouth = {});
    void setStandingPlacement(std::array<float, 3> translation, float yawRadians = 0.f);
    static std::pair<std::size_t, double> standingIdle(double seconds);
    std::optional<HeadTarget> headTarget() const;
    HeadAxes headAxes() const;
    SpringSummary springSummary() const;
    const CharacterSpec& character() const { return *character_; }
    std::size_t outfit() const { return outfit_; }
    const std::optional<StandingBounds>& standingBounds() const { return standingBounds_; }
    const std::optional<ClassroomCamera>& classroomCamera() const { return classroomCamera_; }
    std::array<float, 3> standingRootOffset() const { return standingRootOffset_; }
    bool isClassroom() const { return classroomCamera_.has_value(); }
    bool hasClassroom() const { return classroomCamera_.has_value(); }
    bool showSeatedProps() const { return seatedPropsVisible_; }

    std::vector<PixelImage> images{PixelImage{}};
    std::vector<Primitive> primitives;
    std::array<PixelImage, 4> stockingMaps;
    ZzzMaps zzzMaps;

private:
    const CharacterSpec* character_ = &defaultCharacter();
    std::size_t outfit_ = 0;
    bool seatedPropsVisible_ = true;
    std::optional<StandingBounds> standingBounds_;
    std::optional<ClassroomCamera> classroomCamera_;
    std::array<float, 3> standingRootOffset_{0.f, 0.f, 0.f};
    std::array<float, 4> standingPlacement_{0.f, 0.f, 0.f, 0.f};
    std::unique_ptr<ActorRig> rig_;

    friend Scene loadCharacterScene(const CharacterSpec& character, const std::filesystem::path& assetsDir,
        std::size_t outfit, const std::filesystem::path& standingAssets);
    friend Scene loadClassroomScene(const CharacterSpec& character, const std::filesystem::path& classroomAssets,
        std::size_t outfit, const std::filesystem::path& assetsDir);
};

Scene loadCharacterScene(const CharacterSpec& character, const std::filesystem::path& assetsDir,
    std::size_t outfit, const std::filesystem::path& standingAssets = {});
bool hasClassroomAssets(const CharacterSpec& character, const std::filesystem::path& directory);
Scene loadClassroomScene(const CharacterSpec& character, const std::filesystem::path& classroomAssets,
    std::size_t outfit = 0, const std::filesystem::path& assetsDir = {});
PixelImage readPng(const std::filesystem::path& path);
void writePng(const std::filesystem::path& path, const PixelImage& image);
}
