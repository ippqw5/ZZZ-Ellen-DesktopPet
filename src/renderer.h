#pragma once

#include "scene.h"

#include <slang-rhi.h>

namespace zzz {
void check(rhi::Result result, const char* call);
// Each row starts at a word boundary, with the leftmost pixel in the low bit.
constexpr int hitMaskWordsPerRow(int width) { return (width + 31) / 32; }
constexpr int alignedCropExtent(int extent)
{
    constexpr int alignment = 16;
    return (extent + alignment - 1) / alignment * alignment;
}

inline constexpr int desktopReferenceWidth = 1920;
inline constexpr int desktopReferenceHeight = 1080;

struct RenderArea {
    int x = 0, y = 0, width = 0, height = 0;
    bool operator==(const RenderArea&) const = default;
    bool contains(RenderArea other) const
    {
        return other.x >= x && other.y >= y && other.x + other.width <= x + width &&
            other.y + other.height <= y + height;
    }
};

struct FrameSignal {
    rhi::IFence* fence;
    std::uint64_t value;
};

struct ActorOverlay {
    const Scene* pose = nullptr;
    std::size_t scene = 0;
    bool hideChair = false;
};

class Renderer {
public:
    Renderer(const Scene& scene, const std::filesystem::path& shader, int width, int height, bool stockings);
    std::size_t addScene(const Scene& scene);
    void shareFraming(std::size_t first, std::size_t second);
    void resize(int width, int height, std::optional<std::size_t> cropScene = {}, bool pickup = false,
        std::optional<std::size_t> pairedCropScene = {});
    void coverPose(const Scene& pose, std::size_t scene);
    void render(const Scene* pose = nullptr, std::size_t scene = 0, bool opaque = false, bool prepareHitMask = false,
        rhi::ITexture* presentation = nullptr, std::optional<FrameSignal> ready = {},
        bool classroomBackground = false, bool circularVignette = false,
        std::optional<ActorOverlay> actorOverlay = {});
    PixelImage readPixels() const;
    bool updateHitMask(std::vector<std::uint32_t>& mask, bool ready = false) const;
    void copyPremultiplied(std::uint8_t* destination, int width, int height,
        int offsetX, int offsetY, int fullWidth, int fullHeight) const;
    void writeCamera(const std::filesystem::path& path, std::size_t scene = 0) const;
    std::array<float, 3> projectHead(const HeadTarget& head, std::size_t scene, bool classroomBackground = false) const;

    rhi::IDevice* device() const { return device_.get(); }
    rhi::ICommandQueue* queue() const { return queue_.get(); }
    rhi::ITexture* color() const { return color_.get(); }
    RenderArea renderArea() const { return area_; }
    int canvasWidth() const { return canvasWidth_; }
    int canvasHeight() const { return canvasHeight_; }
    void setAvatarPerspective(bool enabled) { avatarPerspective_ = enabled; }
    bool avatarPerspective() const { return avatarPerspective_; }
    void setClassroomCameraDistance(float distance);
    float classroomCameraDistance() const { return classroomCameraDistance_; }

private:
    struct Draw {
        rhi::ComPtr<rhi::IBuffer> vertices, indices;
        Material material;
        std::uint32_t count;
        float depth;
        std::size_t primitive;
        bool classroomOnly = false;
        bool seatedOnly = false;
    };

    struct Framing {
        float width, height, centerAboveFloor, centerZ;
    };

    struct SceneBuffers {
        struct BodyMaps {
            rhi::ComPtr<rhi::ITexture> n, m, a;
        };
        std::array<rhi::ComPtr<rhi::ITexture>, 4> stockingMaps;
        rhi::ComPtr<rhi::ITexture> faceLightmap, matcapMetal;
        std::array<BodyMaps, 3> bodyMaps;
        bool hasZzzMaps = false;
        bool showSeatedProps = true;
        HeadAxes headAxes{};
        std::vector<rhi::ComPtr<rhi::ITexture>> images;
        std::vector<Draw> draws;
        std::array<float, 4> right, up, towardEye;
        std::array<float, 4> avatarPerspRight, avatarPerspUp, avatarPerspTowardEye;
        std::array<float, 4> avatarPerspClipW{0, 0, 0, 1};
        std::array<float, 4> avatarCameraPos{0, 0, 1, 2.4f};
        float avatarPerspNearBoost = 1.f, avatarPerspFarScale = 1.f;
        std::array<float, 4> perspRight, perspUp, perspTowardEye;
        std::array<float, 4> perspClipW{0, 0, 0, 1};
        std::array<float, 4> classroomOrthoRight{1, 0, 0, 0}, classroomOrthoUp{0, 1, 0, 0}, classroomOrthoTowardEye{0, 0, 1, 0};
        std::array<float, 4> cameraPos{0, 0, 1, 2.4f};
        std::array<float, 4> shadowRight{1, 0, 0, 0}, shadowUp{0, 1, 0, 0}, shadowDepth{0, 0, 1, 0};
        Bounds extents, idleCoverage, pickupCoverage, worldBounds;
        float floor;
        std::optional<Framing> sharedFraming;
        std::optional<ClassroomCamera> classroomCamera;
        std::size_t outfit = 0;
        float stockingShaderVariant = 0.0f;
    };

    void fitCamera(SceneBuffers& scene) const;
    void fitClassroomCamera(SceneBuffers& scene, const ClassroomCamera& camera, bool circularVignette) const;
    void resizeTargets(RenderArea area);
    void encodeHitMask(rhi::ICommandEncoder* encoder);
    void encodePresentation(rhi::ICommandEncoder* encoder, rhi::ITexture* target) const;
    int canvasWidth_ = 0, canvasHeight_ = 0;
    RenderArea area_;
    bool stockings_, hasCharLut_ = false, avatarPerspective_ = true;
    float classroomCameraDistance_ = 0.78f;
    rhi::ComPtr<rhi::IDevice> device_;
    rhi::ComPtr<rhi::ICommandQueue> queue_;
    rhi::ComPtr<rhi::ITexture> color_, postSource_, coverage_, depth_, shadowMap_, charLut_;
    rhi::ComPtr<rhi::ITexture> hdrColor_, hdrColorMs_, rimTarget_, rimTargetMs_, normalTarget_, normalTargetMs_;
    rhi::ComPtr<rhi::IRenderPipeline> solid_, blend_, outline_, shadowPipeline_, postPipeline_;
    rhi::ComPtr<rhi::IRenderPipeline> solidZzz_, blendZzz_, outlineZzz_, zzzResolvePipeline_;
    rhi::ComPtr<rhi::IComputePipeline> hitMaskPipeline_;
    rhi::ComPtr<rhi::IBuffer> hitMaskWords_, hitMaskReadback_;
    rhi::ComPtr<rhi::ISampler> sampler_;
    std::vector<SceneBuffers> scenes_;
};
}
