#include "renderer.h"
#include "camera.h"

#include <slang-rhi/shader-cursor.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace zzz {
using namespace rhi;
using namespace DirectX;

void check(rhi::Result result, const char* call)
{
    if (SLANG_FAILED(result))
        throw std::runtime_error(std::string(call) + " (code " + std::to_string(result) + ")");
}

namespace {
constexpr auto colorFormat = Format::BGRA8Unorm;
constexpr std::uint32_t samples = 4;

struct Diagnostics : IDebugCallback {
    void SLANG_MCALL handleMessage(DebugMessageType type, DebugMessageSource, const char* message) noexcept override
    {
        if (type != DebugMessageType::Info) std::fprintf(stderr, "RHI: %s\n", message);
    }
};

void compileCheck(rhi::Result result, const ComPtr<slang::IBlob>& diagnostics, const char* call)
{
    if (SLANG_FAILED(result) && diagnostics && diagnostics->getBufferSize())
        throw std::runtime_error(std::string(call) + ": " + static_cast<const char*>(diagnostics->getBufferPointer()));
    check(result, call);
}

slang::IModule* loadModule(IDevice* device, const std::filesystem::path& shader)
{
    std::ifstream file(shader, std::ios::binary);
    if (!file) throw std::runtime_error("Missing Slang shader: " + shader.string());
    const std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    auto session = device->getSlangSession();
    ComPtr<slang::IBlob> diagnostics;
    auto* module = session->loadModuleFromSourceString("ellen", "ellen.slang", source.c_str(), diagnostics.writeRef());
    compileCheck(module ? SLANG_OK : SLANG_FAIL, diagnostics, "load Slang module");
    return module;
}

ComPtr<IShaderProgram> makeProgram(IDevice* device, slang::IModule* module, std::initializer_list<const char*> names)
{
    std::vector<ComPtr<slang::IEntryPoint>> entries;
    std::vector<slang::IComponentType*> components{module};
    for (const auto* name : names) {
        check(module->findEntryPointByName(name, entries.emplace_back().writeRef()), name);
        components.push_back(entries.back().get());
    }
    ComPtr<slang::IBlob> diagnostics;
    ComPtr<slang::IComponentType> composite, linked;
    auto result = device->getSlangSession()->createCompositeComponentType(components.data(), components.size(),
        composite.writeRef(), diagnostics.writeRef());
    compileCheck(result, diagnostics, "compose Slang shader");
    result = composite->link(linked.writeRef(), diagnostics.writeRef());
    compileCheck(result, diagnostics, "link Slang shader");
    ShaderProgramDesc desc;
    desc.slangGlobalScope = linked;
    ComPtr<IShaderProgram> program;
    check(device->createShaderProgram(desc, program.writeRef()), "create RHI shader");
    return program;
}

ComPtr<ITexture> upload(IDevice* device, const PixelImage& image, Format format)
{
    TextureDesc desc;
    desc.size = {std::uint32_t(image.width), std::uint32_t(image.height), 1};
    desc.format = format;
    desc.mipCount = 1;
    desc.usage = TextureUsage::ShaderResource | TextureUsage::CopyDestination;
    desc.defaultState = ResourceState::ShaderResource;
    SubresourceData initial{};
    initial.data = image.rgba.data();
    initial.rowPitch = image.width * 4;
    initial.slicePitch = image.width * image.height * 4;
    ComPtr<ITexture> texture;
    check(device->createTexture(desc, &initial, texture.writeRef()), "upload texture");
    return texture;
}

ComPtr<IBuffer> uploadBuffer(IDevice* device, const void* elements, std::size_t bytes, BufferUsage usage,
    ResourceState state)
{
    BufferDesc desc;
    desc.size = bytes;
    desc.usage = usage;
    desc.defaultState = state;
    ComPtr<IBuffer> buffer;
    check(device->createBuffer(desc, elements, buffer.writeRef()), "upload mesh buffer");
    return buffer;
}

std::array<float, 4> projection(FXMVECTOR axis, float scale, float center)
{
    XMFLOAT3 direction;
    XMStoreFloat3(&direction, axis * scale);
    return {direction.x, direction.y, direction.z, -center * scale};
}

std::pair<ComPtr<ISlangBlob>, SubresourceLayout> readColor(IDevice* device, ITexture* texture)
{
    ComPtr<ISlangBlob> pixels;
    SubresourceLayout layout{};
    check(device->readTexture(texture, 0, 0, pixels.writeRef(), &layout), "read composited color");
    return {std::move(pixels), layout};
}
}

Renderer::Renderer(const Scene& scene, const std::filesystem::path& shader, int width, int height, bool stockings)
    : stockings_(stockings)
{
    static Diagnostics diagnostics;
    DeviceDesc deviceDesc;
    deviceDesc.deviceType = DeviceType::D3D12;
    deviceDesc.slang.targetProfile = "sm_6_0";
    deviceDesc.debugCallback = &diagnostics;
#ifndef NDEBUG
    deviceDesc.enableValidation = true;
    getRHI()->enableDebugLayers();
#endif
    check(getRHI()->createDevice(deviceDesc, device_.writeRef()), "create D3D12 RHI device");
    check(device_->getQueue(QueueType::Graphics, queue_.writeRef()), "get RHI graphics queue");
    resize(width, height);

    const VertexStreamDesc stream{sizeof(Vertex), InputSlotClass::PerVertex, 0};
    const InputElementDesc elements[]{
        {"POSITION", 0, Format::RGB32Float, offsetof(Vertex, position), 0},
        {"NORMAL", 0, Format::RGB32Float, offsetof(Vertex, normal), 0},
        {"NORMAL", 1, Format::RGB32Float, offsetof(Vertex, smoothNormal), 0},
        {"TEXCOORD", 0, Format::RG32Float, offsetof(Vertex, uv), 0},
    };
    InputLayoutDesc layoutDesc;
    layoutDesc.inputElements = elements;
    layoutDesc.inputElementCount = 4;
    layoutDesc.vertexStreams = &stream;
    layoutDesc.vertexStreamCount = 1;
    ComPtr<IInputLayout> layout;
    check(device_->createInputLayout(layoutDesc, layout.writeRef()), "create mesh vertex layout");

    auto* module = loadModule(device_, shader);
    const auto program = makeProgram(device_, module, {"vertexMain", "fragmentMain"});
    ColorTargetDesc target;
    target.format = colorFormat;
    RenderPipelineDesc pipeline;
    pipeline.program = program;
    pipeline.inputLayout = layout;
    pipeline.targets = &target;
    pipeline.targetCount = 1;
    pipeline.rasterizer.cullMode = CullMode::None;
    pipeline.rasterizer.frontFace = FrontFaceMode::CounterClockwise;
    pipeline.depthStencil.format = Format::D32Float;
    pipeline.depthStencil.depthTestEnable = true;
    pipeline.depthStencil.depthWriteEnable = true;
    pipeline.depthStencil.depthFunc = ComparisonFunc::LessEqual;
    pipeline.multisample.sampleCount = samples;
    check(device_->createRenderPipeline(pipeline, solid_.writeRef()), "create solid pipeline");

    const auto outlineProgram = makeProgram(device_, module, {"outlineVertexMain", "outlineFragmentMain"});
    RenderPipelineDesc outlineDesc = pipeline;
    outlineDesc.program = outlineProgram;
    outlineDesc.rasterizer.cullMode = CullMode::Front;
    check(device_->createRenderPipeline(outlineDesc, outline_.writeRef()), "create outline pipeline");

    target.enableBlend = true;
    target.color.dstFactor = BlendFactor::InvSrcAlpha;
    target.alpha.dstFactor = BlendFactor::InvSrcAlpha;
    pipeline.depthStencil.depthWriteEnable = false;
    check(device_->createRenderPipeline(pipeline, blend_.writeRef()), "create translucent pipeline");

    const auto shadowProgram = makeProgram(device_, module, {"shadowVertexMain"});
    RenderPipelineDesc shadowDesc;
    shadowDesc.program = shadowProgram;
    shadowDesc.inputLayout = layout;
    shadowDesc.targetCount = 0;
    shadowDesc.rasterizer.cullMode = CullMode::None;
    shadowDesc.rasterizer.frontFace = FrontFaceMode::CounterClockwise;
    shadowDesc.depthStencil.format = Format::D32Float;
    shadowDesc.depthStencil.depthTestEnable = true;
    shadowDesc.depthStencil.depthWriteEnable = true;
    shadowDesc.depthStencil.depthFunc = ComparisonFunc::LessEqual;
    check(device_->createRenderPipeline(shadowDesc, shadowPipeline_.writeRef()), "create shadow pipeline");

    const auto postProgram = makeProgram(device_, module, {"postVertexMain", "postFragmentMain"});
    ColorTargetDesc postTarget;
    postTarget.format = colorFormat;
    RenderPipelineDesc postDesc;
    postDesc.program = postProgram;
    postDesc.targets = &postTarget;
    postDesc.targetCount = 1;
    postDesc.rasterizer.cullMode = CullMode::None;
    check(device_->createRenderPipeline(postDesc, postPipeline_.writeRef()), "create circular post-process pipeline");

    // ZZZ-equivalent multi-pass character pipelines (3-MRT GBuffer -> DeferredShading + UberPost resolve).
    const auto zzzGbufferProgram = makeProgram(device_, module, {"vertexMain", "zzzGbufferFragmentMain"});
    const auto zzzOutlineProgram = makeProgram(device_, module, {"outlineVertexMain", "zzzOutlineFragmentMain"});
    const auto zzzResolveProgram = makeProgram(device_, module, {"postVertexMain", "zzzResolveFragmentMain"});
    std::array<ColorTargetDesc, 3> zzzTargets{};
    zzzTargets[0].format = Format::RGBA16Float;
    zzzTargets[1].format = Format::RGBA8Unorm;
    zzzTargets[2].format = Format::RGBA8Unorm;
    RenderPipelineDesc zzzSolidDesc = pipeline;
    zzzSolidDesc.program = zzzGbufferProgram;
    zzzSolidDesc.targets = zzzTargets.data();
    zzzSolidDesc.targetCount = std::uint32_t(zzzTargets.size());
    zzzSolidDesc.depthStencil.depthWriteEnable = true;
    check(device_->createRenderPipeline(zzzSolidDesc, solidZzz_.writeRef()), "create ZZZ solid GBuffer pipeline");

    RenderPipelineDesc zzzOutlineDesc = zzzSolidDesc;
    zzzOutlineDesc.program = zzzOutlineProgram;
    zzzOutlineDesc.rasterizer.cullMode = CullMode::Front;
    check(device_->createRenderPipeline(zzzOutlineDesc, outlineZzz_.writeRef()), "create ZZZ outline GBuffer pipeline");

    auto zzzBlendTargets = zzzTargets;
    zzzBlendTargets[0].enableBlend = true;
    zzzBlendTargets[0].color.dstFactor = BlendFactor::InvSrcAlpha;
    zzzBlendTargets[0].alpha.dstFactor = BlendFactor::InvSrcAlpha;
    for (int i = 1; i < 3; ++i) {
        zzzBlendTargets[i].enableBlend = true;
        zzzBlendTargets[i].color.srcFactor = BlendFactor::Zero;
        zzzBlendTargets[i].color.dstFactor = BlendFactor::One;
        zzzBlendTargets[i].alpha.srcFactor = BlendFactor::Zero;
        zzzBlendTargets[i].alpha.dstFactor = BlendFactor::One;
    }
    RenderPipelineDesc zzzBlendDesc = zzzSolidDesc;
    zzzBlendDesc.targets = zzzBlendTargets.data();
    zzzBlendDesc.depthStencil.depthWriteEnable = false;
    check(device_->createRenderPipeline(zzzBlendDesc, blendZzz_.writeRef()), "create ZZZ translucent GBuffer pipeline");

    RenderPipelineDesc zzzResolveDesc = postDesc;
    zzzResolveDesc.program = zzzResolveProgram;
    check(device_->createRenderPipeline(zzzResolveDesc, zzzResolvePipeline_.writeRef()), "create ZZZ deferred resolve pipeline");

    TextureDesc shadowTex;
    shadowTex.size = {2048, 2048, 1};
    shadowTex.mipCount = 1;
    shadowTex.format = Format::D32Float;
    shadowTex.usage = TextureUsage::DepthStencil | TextureUsage::ShaderResource;
    shadowTex.defaultState = ResourceState::ShaderResource;
    check(device_->createTexture(shadowTex, nullptr, shadowMap_.writeRef()), "create sun shadow map");

    const auto lutFile = shader.parent_path() / "InternalLut_Char_1024x32.png";
    if (std::filesystem::is_regular_file(lutFile)) {
        charLut_ = upload(device_, readPng(lutFile), Format::RGBA8Unorm);
        hasCharLut_ = true;
    } else {
        charLut_ = upload(device_, PixelImage{}, Format::RGBA8Unorm);
        hasCharLut_ = false;
    }

    const auto hitMaskProgram = makeProgram(device_, module, {"packHitMask"});
    ComputePipelineDesc compute;
    compute.program = hitMaskProgram.get();
    check(device_->createComputePipeline(compute, hitMaskPipeline_.writeRef()), "create hit mask pipeline");
    check(device_->createSampler(SamplerDesc{}, sampler_.writeRef()), "create sampler");
    addScene(scene);
}

void Renderer::resizeTargets(RenderArea area)
{
    area.width = std::min(alignedCropExtent(area.width), canvasWidth_ - area.x);
    area.height = std::min(alignedCropExtent(area.height), canvasHeight_ - area.y);
    const bool sizeChanged = area_.width != area.width || area_.height != area.height;
    area_ = area;
    if (color_ && !sizeChanged) return;
    if (color_) check(queue_->waitOnHost(), "finish previous render size");
    hitMaskWords_.setNull();
    hitMaskReadback_.setNull();
    TextureDesc texture;
    texture.size = {std::uint32_t(area.width), std::uint32_t(area.height), 1};
    texture.mipCount = 1;
    texture.format = colorFormat;
    texture.usage = TextureUsage::RenderTarget | TextureUsage::CopySource | TextureUsage::ResolveDestination |
        TextureUsage::ShaderResource;
    texture.defaultState = ResourceState::ResolveDestination;
    check(device_->createTexture(texture, nullptr, color_.writeRef()), "create composited color");
    check(device_->createTexture(texture, nullptr, postSource_.writeRef()), "create post-process resolve source");

    texture.format = Format::RGBA16Float;
    check(device_->createTexture(texture, nullptr, hdrColor_.writeRef()), "create ZZZ HDR color");
    texture.format = Format::RGBA8Unorm;
    check(device_->createTexture(texture, nullptr, rimTarget_.writeRef()), "create ZZZ rim target");
    check(device_->createTexture(texture, nullptr, normalTarget_.writeRef()), "create ZZZ normal target");

    texture.type = TextureType::Texture2DMS;
    texture.sampleCount = samples;
    texture.format = colorFormat;
    texture.usage = TextureUsage::RenderTarget | TextureUsage::ResolveSource;
    texture.defaultState = ResourceState::RenderTarget;
    check(device_->createTexture(texture, nullptr, coverage_.writeRef()), "create multisample color");
    texture.format = Format::RGBA16Float;
    check(device_->createTexture(texture, nullptr, hdrColorMs_.writeRef()), "create multisample ZZZ HDR color");
    texture.format = Format::RGBA8Unorm;
    check(device_->createTexture(texture, nullptr, rimTargetMs_.writeRef()), "create multisample ZZZ rim target");
    check(device_->createTexture(texture, nullptr, normalTargetMs_.writeRef()), "create multisample ZZZ normal target");

    texture.format = Format::D32Float;
    texture.usage = TextureUsage::DepthStencil | TextureUsage::ShaderResource;
    texture.defaultState = ResourceState::DepthWrite;
    check(device_->createTexture(texture, nullptr, depth_.writeRef()), "create multisample depth");
}

std::size_t Renderer::addScene(const Scene& scene)
{
    SceneBuffers buffers;
    buffers.outfit = scene.outfit();
    buffers.stockingShaderVariant = scene.character().outfit(scene.outfit()).stockingShaderVariant;
    for (const auto& image : scene.images) buffers.images.push_back(upload(device_, image, Format::RGBA8UnormSrgb));
    for (std::size_t i = 0; i < buffers.stockingMaps.size(); ++i)
        buffers.stockingMaps[i] = upload(device_, scene.stockingMaps[i], i == 3 ? Format::RGBA8UnormSrgb : Format::RGBA8Unorm);
    buffers.faceLightmap = upload(device_, scene.zzzMaps.faceLightmap, Format::RGBA8Unorm);
    buffers.matcapMetal = upload(device_, scene.zzzMaps.matcapMetal, Format::RGBA8UnormSrgb);
    for (std::size_t i = 0; i < buffers.bodyMaps.size(); ++i) {
        buffers.bodyMaps[i].n = upload(device_, scene.zzzMaps.body[i].normal, Format::RGBA8Unorm);
        buffers.bodyMaps[i].m = upload(device_, scene.zzzMaps.body[i].material, Format::RGBA8Unorm);
        buffers.bodyMaps[i].a = upload(device_, scene.zzzMaps.body[i].aux, Format::RGBA8Unorm);
    }
    buffers.hasZzzMaps = scene.zzzMaps.hasFullMaps;
    buffers.showSeatedProps = scene.showSeatedProps();
    buffers.headAxes = scene.headAxes();

    const auto [eye, right, up] = CameraAxes{};
    const float inf = std::numeric_limits<float>::infinity();
    float left = inf, low = inf, far = inf, rightEdge = -inf, high = -inf, near = -inf;
    float floor = inf;
    const auto includePoint = [&](const std::array<float, 3>& position) {
        const auto x = project(position, right);
        const auto y = project(position, up);
        const auto z = project(position, eye);
        left = std::min(left, x);
        rightEdge = std::max(rightEdge, x);
        low = std::min(low, y);
        high = std::max(high, y);
        far = std::min(far, z);
        near = std::max(near, z);
        return z;
    };
    const auto& bounds = scene.standingBounds();
    if (bounds) {
        for (float x : {bounds->world.minimum[0], bounds->world.maximum[0]})
            for (float y : {bounds->world.minimum[1], bounds->world.maximum[1]})
                for (float z : {bounds->world.minimum[2], bounds->world.maximum[2]}) includePoint({x, y, z});
    }
    for (std::size_t i = 0; i < scene.primitives.size(); ++i) {
        const auto& primitive = scene.primitives[i];
        float drawDepth = 0;
        ComPtr<IBuffer> vertices;
        if (primitive.sharedVertices) {
            const auto& owner = buffers.draws.at(*primitive.sharedVertices);
            vertices = owner.vertices;
            drawDepth = owner.depth;
        } else {
            for (const auto& vertex : primitive.vertices) {
                if (primitive.classroomOnly) {
                    drawDepth += project(vertex.position, eye);
                } else if (bounds) {
                    drawDepth += project(vertex.position, eye);
                    floor = std::min(floor, project(vertex.position, up));
                } else {
                    drawDepth += includePoint(vertex.position);
                }
            }
            drawDepth /= primitive.vertices.size();
            auto usage = BufferUsage::VertexBuffer;
            if (primitive.animated) usage |= BufferUsage::CopyDestination;
            vertices = uploadBuffer(device_, primitive.vertices.data(), primitive.vertices.size() * sizeof(Vertex),
                usage, ResourceState::VertexBuffer);
        }
        buffers.draws.push_back({
            std::move(vertices),
            uploadBuffer(device_, primitive.indices.data(), primitive.indices.size() * sizeof(std::uint32_t),
                BufferUsage::IndexBuffer, ResourceState::IndexBuffer),
            primitive.material,
            std::uint32_t(primitive.indices.size()),
            drawDepth,
            i,
            primitive.classroomOnly,
            primitive.seatedOnly,
        });
    }
    if (scene.hasClassroom() && bounds) {
        // Align unified Stand-Seat-Chair bounds to avatarProjectionCenter (973, 593 in 1920x1080)
        // with pickup-equivalent headroom so 150% zoom fits cleanly inside the 1040x1216 client window.
        const float idleW = bounds->idle.maximum[0] - bounds->idle.minimum[0];
        const float idleH = bounds->idle.maximum[1] - bounds->idle.minimum[1];
        const float idleCX = (bounds->idle.minimum[0] + bounds->idle.maximum[0]) * 0.5f;
        const float idleCY = (bounds->idle.minimum[1] + bounds->idle.maximum[1]) * 0.5f;
        const float spanY = idleH * 1.25f;
        const float spanX = idleW * 1.25f;
        const float viewH = 1.14f * spanY;
        const float cx = idleCX - 0.0135417f * (viewH * (16.f / 9.f) * 0.5f);
        const float cy = idleCY + 0.0981481f * (viewH * 0.5f);
        left = cx - spanX * 0.5f;
        rightEdge = cx + spanX * 0.5f;
        low = cy - spanY * 0.5f;
        high = cy + spanY * 0.5f;
        floor = bounds->idle.minimum[1];
    }
    buffers.extents = {{left, low, far}, {rightEdge, high, near}};
    buffers.idleCoverage = bounds ? bounds->idle : buffers.extents;
    buffers.pickupCoverage = bounds ? bounds->pickup : buffers.extents;
    Bounds worldBox{{inf, inf, inf}, {-inf, -inf, -inf}};
    for (const auto& primitive : scene.primitives) {
        if (primitive.classroomOnly || primitive.sharedVertices) continue;
        for (std::size_t a = 0; a < 3; ++a) {
            worldBox.minimum[a] = std::min(worldBox.minimum[a], primitive.bounds.minimum[a]);
            worldBox.maximum[a] = std::max(worldBox.maximum[a], primitive.bounds.maximum[a]);
        }
    }
    if (!std::isfinite(worldBox.minimum[0])) worldBox = {{-1.f, 0.f, -1.f}, {1.f, 2.f, 1.f}};
    buffers.worldBounds = worldBox;
    buffers.floor = bounds ? floor : low;
    buffers.classroomCamera = scene.classroomCamera();
    if (buffers.classroomCamera) {
        const XMVECTOR sunDir = XMVector3Normalize(XMVectorSet(0.7603167f, 0.4617485f, -0.4568444f, 0.f));
        const XMVECTOR sunRight = XMVector3Normalize(XMVector3Cross(XMVectorSet(0.f, 1.f, 0.f, 0.f), sunDir));
        const XMVECTOR sunUp = XMVector3Cross(sunDir, sunRight);
        const XMVECTOR center = XMVectorSet(-0.3f, 1.55f, 0.3f, 0.f);
        buffers.shadowRight = projection(sunRight, 1.f / 5.4f, XMVectorGetX(XMVector3Dot(center, sunRight)));
        buffers.shadowUp = projection(sunUp, 1.f / 3.2f, XMVectorGetX(XMVector3Dot(center, sunUp)));
        const auto depthAxis = projection(sunDir, -1.f / 13.0f, XMVectorGetX(XMVector3Dot(center, sunDir)));
        buffers.shadowDepth = {depthAxis[0], depthAxis[1], depthAxis[2], 0.5f + depthAxis[3]};
    }
    fitCamera(buffers);
    std::stable_sort(buffers.draws.begin(), buffers.draws.end(), [](const Draw& a, const Draw& b) {
        if (a.material.alpha == AlphaMode::blend && b.material.alpha == AlphaMode::blend)
            return a.depth < b.depth;
        return a.material.alpha != AlphaMode::blend && b.material.alpha == AlphaMode::blend;
    });
    scenes_.push_back(std::move(buffers));
    return scenes_.size() - 1;
}

void Renderer::render(const Scene* pose, std::size_t scene, bool opaque, bool prepareHitMask, ITexture* presentation,
    std::optional<FrameSignal> ready, bool classroomBackground, bool circularVignette,
    std::optional<ActorOverlay> actorOverlay)
{
    auto& buffers = scenes_.at(scene);
    const bool hasUnifiedCam = buffers.classroomCamera.has_value();
    const bool useClassroom = classroomBackground && hasUnifiedCam;
    const bool runCircularPost = useClassroom && circularVignette;
    const bool useIsotropicCam = runCircularPost || (hasUnifiedCam && !opaque);
    const bool hasOverlay = actorOverlay.has_value() && actorOverlay->pose != nullptr;
    SceneBuffers* actorBuf = hasOverlay ? &scenes_.at(actorOverlay->scene) : nullptr;
    if (pose) {
        if (pose->classroomCamera()) buffers.classroomCamera = pose->classroomCamera();
        buffers.showSeatedProps = pose->showSeatedProps();
        buffers.headAxes = pose->headAxes();
    }
    if (hasOverlay) {
        actorBuf->headAxes = actorOverlay->pose->headAxes();
    }
    if (hasUnifiedCam) {
        fitClassroomCamera(buffers, *buffers.classroomCamera, useIsotropicCam);
    }
    const auto skipBaseDraw = [&](const Draw& draw) {
        if (!useClassroom && draw.classroomOnly) return true;
        if (draw.seatedOnly && !buffers.showSeatedProps) return true;
        if (draw.material.skipWhenZzz && buffers.hasZzzMaps) return true;
        if (hasOverlay) {
            if (draw.material.surface == ClassroomSurface::character) return true;
            if (actorOverlay->hideChair && !draw.classroomOnly) return true;
        }
        return false;
    };
    const auto encoder = queue_->createCommandEncoder();
    if (pose) {
        for (const auto& draw : buffers.draws) {
            if (skipBaseDraw(draw)) continue;
            const auto& primitive = pose->primitives.at(draw.primitive);
            if (primitive.animated && !primitive.sharedVertices)
                check(encoder->uploadBufferData(draw.vertices, 0, primitive.vertices.size() * sizeof(Vertex),
                    primitive.vertices.data()), "upload animated vertices");
        }
    }
    if (hasOverlay) {
        for (const auto& draw : actorBuf->draws) {
            if (draw.material.skipWhenZzz && actorBuf->hasZzzMaps) continue;
            const auto& primitive = actorOverlay->pose->primitives.at(draw.primitive);
            if (primitive.animated && !primitive.sharedVertices)
                check(encoder->uploadBufferData(draw.vertices, 0, primitive.vertices.size() * sizeof(Vertex),
                    primitive.vertices.data()), "upload overlay animated vertices");
        }
    }
    std::array<float, 4> activeShadowRight = buffers.shadowRight;
    std::array<float, 4> activeShadowUp = buffers.shadowUp;
    std::array<float, 4> activeShadowDepth = buffers.shadowDepth;
    const bool runAvatarShadow = !useClassroom && (hasOverlay ? actorBuf->hasZzzMaps : buffers.hasZzzMaps);
    if (runAvatarShadow) {
        const float inf = std::numeric_limits<float>::infinity();
        Bounds box{{inf, inf, inf}, {-inf, -inf, -inf}};
        const auto includeBox = [&](const Bounds& b) {
            for (std::size_t a = 0; a < 3; ++a) {
                box.minimum[a] = std::min(box.minimum[a], b.minimum[a]);
                box.maximum[a] = std::max(box.maximum[a], b.maximum[a]);
            }
        };
        if (pose) {
            for (const auto& primitive : pose->primitives) {
                if (primitive.classroomOnly || primitive.sharedVertices ||
                    (primitive.seatedOnly && !buffers.showSeatedProps))
                    continue;
                if (hasOverlay && (primitive.material.surface == ClassroomSurface::character || actorOverlay->hideChair))
                    continue;
                includeBox(primitive.bounds);
            }
        }
        if (hasOverlay) {
            for (const auto& primitive : actorOverlay->pose->primitives) {
                if (primitive.sharedVertices) continue;
                includeBox(primitive.bounds);
            }
        }
        if (!std::isfinite(box.minimum[0])) box = buffers.worldBounds;
        // Both projections share these axes. Align the avatar self-shadow map to the
        // +67 deg screen-right, 0 deg elevation face/hair-stencil key (NapStencilShadowCaster);
        // transparent body/face/hair shading directions are reconstructed from camera axes in ellen.slang.
        const auto unitAxis = [](const std::array<float, 4>& plane) {
            return XMVector3Normalize(XMVectorSet(plane[0], plane[1], plane[2], 0.f));
        };
        const auto right = unitAxis(hasUnifiedCam ? buffers.classroomOrthoRight : buffers.right);
        const auto toEye = unitAxis(hasUnifiedCam ? buffers.classroomOrthoTowardEye : buffers.towardEye);
        const XMVECTOR lightDir = XMVector3Normalize(right * 0.920505f + toEye * 0.390731f);
        const XMVECTOR sRight = XMVector3Normalize(XMVector3Cross(XMVectorSet(0.f, 1.f, 0.f, 0.f), lightDir));
        const XMVECTOR sUp = XMVector3Cross(lightDir, sRight);
        float minR = inf, maxR = -inf, minU = inf, maxU = -inf, minL = inf, maxL = -inf;
        for (float x : {box.minimum[0], box.maximum[0]})
            for (float y : {box.minimum[1], box.maximum[1]})
                for (float z : {box.minimum[2], box.maximum[2]}) {
                    const XMVECTOR pt = XMVectorSet(x, y, z, 0.f);
                    const float pr = XMVectorGetX(XMVector3Dot(pt, sRight));
                    const float pu = XMVectorGetX(XMVector3Dot(pt, sUp));
                    const float pl = XMVectorGetX(XMVector3Dot(pt, lightDir));
                    minR = std::min(minR, pr); maxR = std::max(maxR, pr);
                    minU = std::min(minU, pu); maxU = std::max(maxU, pu);
                    minL = std::min(minL, pl); maxL = std::max(maxL, pl);
                }
        constexpr float pad = 0.08f;
        const float halfR = std::max(0.25f, (maxR - minR) * 0.5f + pad);
        const float halfU = std::max(0.25f, (maxU - minU) * 0.5f + pad);
        const float spanL = std::max(0.50f, (maxL - minL) + pad * 2.f);
        activeShadowRight = projection(sRight, 1.f / halfR, (minR + maxR) * 0.5f);
        activeShadowUp = projection(sUp, 1.f / halfU, (minU + maxU) * 0.5f);
        const auto dAxis = projection(lightDir, -1.f / spanL, maxL + pad);
        activeShadowDepth = {dAxis[0], dAxis[1], dAxis[2], dAxis[3]};
    }
    if (useClassroom || runAvatarShadow) {
        encoder->setTextureState(shadowMap_, ResourceState::DepthWrite);
        RenderPassDepthStencilAttachment shadowDepthAttachment;
        shadowDepthAttachment.view = shadowMap_->getDefaultView();
        shadowDepthAttachment.depthLoadOp = LoadOp::Clear;
        shadowDepthAttachment.depthStoreOp = StoreOp::Store;
        shadowDepthAttachment.depthClearValue = 1.f;
        shadowDepthAttachment.stencilLoadOp = LoadOp::DontCare;
        shadowDepthAttachment.stencilStoreOp = StoreOp::DontCare;
        RenderPassDesc shadowPassDesc;
        shadowPassDesc.colorAttachmentCount = 0;
        shadowPassDesc.depthStencilAttachment = &shadowDepthAttachment;
        auto* shadowPass = encoder->beginRenderPass(shadowPassDesc);
        RenderState shadowState;
        shadowState.viewports[0] = Viewport::fromSize(2048.f, 2048.f);
        shadowState.viewportCount = 1;
        shadowState.scissorRects[0] = ScissorRect::fromSize(2048, 2048);
        shadowState.scissorRectCount = 1;
        shadowState.vertexBufferCount = 1;
        const auto drawShadow = [&](const Draw& draw) {
            if (draw.material.surface == ClassroomSurface::skyGlass ||
                draw.material.surface == ClassroomSurface::curtain ||
                draw.material.alpha == AlphaMode::blend)
                return;
            IShaderObject* shadowRoot = shadowPass->bindPipeline(shadowPipeline_);
            const ShaderCursor shadowCursor(shadowRoot);
            check(shadowCursor["shadowRight"].setData(activeShadowRight), "bind shadow right");
            check(shadowCursor["shadowUp"].setData(activeShadowUp), "bind shadow up");
            check(shadowCursor["shadowDepth"].setData(activeShadowDepth), "bind shadow depth");
            shadowState.vertexBuffers[0].buffer = draw.vertices;
            shadowState.indexBuffer.buffer = draw.indices;
            shadowPass->setRenderState(shadowState);
            DrawArguments args;
            args.vertexCount = draw.count;
            shadowPass->drawIndexed(args);
        };
        for (const auto& draw : buffers.draws) {
            if (skipBaseDraw(draw)) continue;
            drawShadow(draw);
        }
        if (hasOverlay) {
            for (const auto& draw : actorBuf->draws) {
                if (draw.material.skipWhenZzz && actorBuf->hasZzzMaps) continue;
                drawShadow(draw);
            }
        }
        shadowPass->end();
        encoder->setTextureState(shadowMap_, ResourceState::ShaderResource);
    }
    const bool runZzzDeferred = !useClassroom && (hasOverlay ? actorBuf->hasZzzMaps : buffers.hasZzzMaps) && !opaque;
    std::array<RenderPassColorAttachment, 3> zzzColors{};
    RenderPassColorAttachment color;
    if (runZzzDeferred) {
        encoder->setTextureState(hdrColor_, ResourceState::ResolveDestination);
        encoder->setTextureState(rimTarget_, ResourceState::ResolveDestination);
        encoder->setTextureState(normalTarget_, ResourceState::ResolveDestination);
        encoder->setTextureState(depth_, ResourceState::DepthWrite);
        zzzColors[0].view = hdrColorMs_->getDefaultView();
        zzzColors[0].resolveTarget = hdrColor_->getDefaultView();
        zzzColors[1].view = rimTargetMs_->getDefaultView();
        zzzColors[1].resolveTarget = rimTarget_->getDefaultView();
        zzzColors[2].view = normalTargetMs_->getDefaultView();
        zzzColors[2].resolveTarget = normalTarget_->getDefaultView();
        zzzColors[2].clearValue[0] = .5f;
        zzzColors[2].clearValue[1] = .5f;
        zzzColors[2].clearValue[2] = 1.f;
        zzzColors[2].clearValue[3] = 0.f;
    } else {
        if (runCircularPost) {
            encoder->setTextureState(postSource_, ResourceState::ResolveDestination);
        } else {
            encoder->setTextureState(color_, ResourceState::ResolveDestination);
        }
        color.view = coverage_->getDefaultView();
        color.resolveTarget = (runCircularPost ? postSource_ : color_)->getDefaultView();
        if (opaque || useClassroom) {
            color.clearValue[0] = .09f;
            color.clearValue[1] = .10f;
            color.clearValue[2] = .13f;
            color.clearValue[3] = 1.f;
        }
    }
    RenderPassDepthStencilAttachment depth;
    depth.view = depth_->getDefaultView();
    depth.stencilLoadOp = LoadOp::DontCare;
    depth.stencilStoreOp = StoreOp::DontCare;
    RenderPassDesc desc;
    desc.colorAttachments = runZzzDeferred ? zzzColors.data() : &color;
    desc.colorAttachmentCount = runZzzDeferred ? uint32_t(zzzColors.size()) : 1u;
    desc.depthStencilAttachment = &depth;
    auto* pass = encoder->beginRenderPass(desc);
    RenderState state;
    if (useIsotropicCam) {
        state.viewports[0] = Viewport::fromSize(float(area_.width), float(area_.height));
    } else {
        // Keep the same projection and pixel scale. Only translate it into the smaller target.
        state.viewports[0] = Viewport::fromSize(float(canvasWidth_), float(canvasHeight_));
        state.viewports[0].originX = -float(area_.x);
        state.viewports[0].originY = -float(area_.y);
    }
    state.viewportCount = 1;
    state.scissorRects[0] = ScissorRect::fromSize(area_.width, area_.height);
    state.scissorRectCount = 1;
    state.vertexBufferCount = 1;
    const std::array<float, 4> orthoClipW{0.f, 0.f, 0.f, 1.f};
    const bool usePersp = hasUnifiedCam ? (useClassroom || avatarPerspective_) : avatarPerspective_;
    const auto& activeRight = hasUnifiedCam
        ? (usePersp ? buffers.perspRight : buffers.classroomOrthoRight)
        : (usePersp ? buffers.avatarPerspRight : buffers.right);
    const auto& activeUp = hasUnifiedCam
        ? (usePersp ? buffers.perspUp : buffers.classroomOrthoUp)
        : (usePersp ? buffers.avatarPerspUp : buffers.up);
    const auto& activeTowardEye = hasUnifiedCam
        ? (usePersp ? buffers.perspTowardEye : buffers.classroomOrthoTowardEye)
        : (usePersp ? buffers.avatarPerspTowardEye : buffers.towardEye);
    const auto& activeClipW = hasUnifiedCam
        ? (usePersp ? buffers.perspClipW : orthoClipW)
        : (usePersp ? buffers.avatarPerspClipW : orthoClipW);
    const auto& activeCameraPos = hasUnifiedCam ? buffers.cameraPos : buffers.avatarCameraPos;
    const auto& activeHead = hasOverlay ? actorBuf->headAxes : buffers.headAxes;
    const std::array<float, 4> headFwd{activeHead.forward[0], activeHead.forward[1], activeHead.forward[2],
        float(hasCharLut_)};
    const std::array<float, 4> headRight{activeHead.right[0], activeHead.right[1], activeHead.right[2], 0.f};
    const float vpW = useIsotropicCam ? float(area_.width) : float(canvasWidth_);
    const float vpH = useIsotropicCam ? float(area_.height) : float(canvasHeight_);
    const std::array<float, 4> viewportSize{vpW, vpH, 1.f / std::max(1.f, vpW), 1.f / std::max(1.f, vpH)};

    const auto bindAndDraw = [&](const SceneBuffers& src, const Draw& draw, bool outlinePass) {
        IRenderPipeline* pipeline = nullptr;
        if (runZzzDeferred) {
            pipeline = outlinePass ? outlineZzz_ : (draw.material.alpha == AlphaMode::blend ? blendZzz_ : solidZzz_);
        } else {
            pipeline = outlinePass ? outline_ : (draw.material.alpha == AlphaMode::blend ? blend_ : solid_);
        }
        IShaderObject* root = pass->bindPipeline(pipeline);
        const ShaderCursor cursor(root);
        check(cursor["cameraRight"].setData(activeRight), "bind camera right");
        check(cursor["cameraUp"].setData(activeUp), "bind camera up");
        check(cursor["cameraTowardEye"].setData(activeTowardEye), "bind camera direction");
        check(cursor["cameraClipW"].setData(activeClipW), "bind camera clip W");
        check(cursor["cameraPosition"].setData(activeCameraPos), "bind camera position");
        check(cursor["baseColor"].setData(draw.material.color), "bind base color");
        const std::array<float, 4> material{float(draw.material.alpha), draw.material.cutoff,
            float(stockings_ && draw.material.stockings), src.stockingShaderVariant};
        check(cursor["material"].setData(material), "bind material");
        if (!runZzzDeferred) {
            const float surfaceType = useClassroom ? float(draw.material.surface) : 0.f;
            const std::array<float, 4> surfaceParams{surfaceType, draw.material.roughness,
                draw.material.metallic, draw.material.emission};
            check(cursor["surfaceParams"].setData(surfaceParams), "bind surface parameters");
        }
        const std::array<float, 4> zzzParams{float(draw.material.zzzKind), float(draw.material.zzzAtlas),
            draw.material.outlineScale, float(src.hasZzzMaps)};
        check(cursor["zzzParams"].setData(zzzParams), "bind ZZZ parameters");
        const std::size_t atlas = std::min<std::size_t>(draw.material.zzzAtlas, src.bodyMaps.size() - 1);
        check(cursor["albedo"].setBinding(src.images.at(draw.material.image)->getDefaultView()), "bind albedo");
        check(cursor["controlM"].setBinding(src.bodyMaps[atlas].m->getDefaultView()), "bind control M");
        check(cursor["surfaceSampler"].setBinding(sampler_), "bind texture sampler");
        if (outlinePass) {
            check(cursor["viewportSize"].setData(viewportSize), "bind viewport size");
        } else {
            check(cursor["shadowRight"].setData(activeShadowRight), "bind shadow right");
            check(cursor["shadowUp"].setData(activeShadowUp), "bind shadow up");
            check(cursor["shadowDepth"].setData(activeShadowDepth), "bind shadow depth");
            check(cursor["headForward"].setData(headFwd), "bind head forward");
            check(cursor["headRight"].setData(headRight), "bind head right");
            check(cursor["controlN"].setBinding(src.bodyMaps[atlas].n->getDefaultView()), "bind control N");
            check(cursor["controlA"].setBinding(src.bodyMaps[atlas].a->getDefaultView()), "bind control A");
            check(cursor["faceLightmap"].setBinding(src.faceLightmap->getDefaultView()), "bind face lightmap");
            check(cursor["stockingAlpha"].setBinding(src.stockingMaps[0]->getDefaultView()), "bind stocking alpha");
            check(cursor["stockingId"].setBinding(src.stockingMaps[1]->getDefaultView()), "bind stocking ID");
            check(cursor["stockingNormal"].setBinding(src.stockingMaps[2]->getDefaultView()), "bind stocking normal");
            check(cursor["matcap"].setBinding(src.stockingMaps[3]->getDefaultView()), "bind MatCap");
            check(cursor["matcapMetal"].setBinding(src.matcapMetal->getDefaultView()), "bind metal MatCap");
            if (!runZzzDeferred) {
                check(cursor["charLut"].setBinding(charLut_->getDefaultView()), "bind character LUT");
            }
            check(cursor["shadowMap"].setBinding(shadowMap_->getDefaultView()), "bind sun shadow map");
        }
        state.vertexBuffers[0].buffer = draw.vertices;
        state.indexBuffer.buffer = draw.indices;
        pass->setRenderState(state);
        DrawArguments args;
        args.vertexCount = draw.count;
        pass->drawIndexed(args);
    };

    for (const auto& draw : buffers.draws) {
        if (skipBaseDraw(draw) || draw.material.alpha == AlphaMode::blend) continue;
        bindAndDraw(buffers, draw, false);
    }
    if (hasOverlay) {
        for (const auto& draw : actorBuf->draws) {
            if ((draw.material.skipWhenZzz && actorBuf->hasZzzMaps) || draw.material.alpha == AlphaMode::blend) continue;
            bindAndDraw(*actorBuf, draw, false);
        }
    }
    if (buffers.hasZzzMaps) {
        for (const auto& draw : buffers.draws) {
            if (skipBaseDraw(draw) || draw.material.alpha == AlphaMode::blend || draw.material.outlineScale <= 0.f) continue;
            bindAndDraw(buffers, draw, true);
        }
    }
    if (hasOverlay && actorBuf->hasZzzMaps) {
        for (const auto& draw : actorBuf->draws) {
            if ((draw.material.skipWhenZzz && actorBuf->hasZzzMaps) ||
                draw.material.alpha == AlphaMode::blend || draw.material.outlineScale <= 0.f) continue;
            bindAndDraw(*actorBuf, draw, true);
        }
    }
    for (const auto& draw : buffers.draws) {
        if (skipBaseDraw(draw) || draw.material.alpha != AlphaMode::blend) continue;
        bindAndDraw(buffers, draw, false);
    }
    if (hasOverlay) {
        for (const auto& draw : actorBuf->draws) {
            if ((draw.material.skipWhenZzz && actorBuf->hasZzzMaps) || draw.material.alpha != AlphaMode::blend) continue;
            bindAndDraw(*actorBuf, draw, false);
        }
    }
    pass->end();
    if (runZzzDeferred) {
        encoder->setTextureState(hdrColor_, ResourceState::ShaderResource);
        encoder->setTextureState(rimTarget_, ResourceState::ShaderResource);
        encoder->setTextureState(normalTarget_, ResourceState::ShaderResource);
        encoder->setTextureState(depth_, ResourceState::ShaderResource);
        encoder->setTextureState(color_, ResourceState::RenderTarget);
        RenderPassColorAttachment resolveColor;
        resolveColor.view = color_->getDefaultView();
        resolveColor.loadOp = LoadOp::Clear;
        resolveColor.storeOp = StoreOp::Store;
        RenderPassDesc resolvePassDesc;
        resolvePassDesc.colorAttachments = &resolveColor;
        resolvePassDesc.colorAttachmentCount = 1;
        auto* resolvePass = encoder->beginRenderPass(resolvePassDesc);
        IShaderObject* resolveRoot = resolvePass->bindPipeline(zzzResolvePipeline_);
        const ShaderCursor resolveCursor(resolveRoot);
        const std::array<float, 4> postParams{float(area_.width), float(area_.height),
            float(usePersp), float(hasCharLut_)};
        check(resolveCursor["postParams"].setData(postParams), "bind ZZZ resolve params");
        check(resolveCursor["cameraRight"].setData(activeRight), "bind ZZZ resolve camera right");
        check(resolveCursor["cameraUp"].setData(activeUp), "bind ZZZ resolve camera up");
        check(resolveCursor["zzzHdrColor"].setBinding(hdrColor_->getDefaultView()), "bind ZZZ HDR color");
        check(resolveCursor["zzzRimTarget"].setBinding(rimTarget_->getDefaultView()), "bind ZZZ rim target");
        check(resolveCursor["zzzNormalTarget"].setBinding(normalTarget_->getDefaultView()), "bind ZZZ normal target");
        check(resolveCursor["zzzDepthMs"].setBinding(depth_->getDefaultView()), "bind ZZZ multisample depth");
        check(resolveCursor["charLut"].setBinding(charLut_->getDefaultView()), "bind ZZZ character LUT");
        check(resolveCursor["surfaceSampler"].setBinding(sampler_), "bind ZZZ resolve sampler");
        RenderState resolveState;
        resolveState.viewports[0] = Viewport::fromSize(float(area_.width), float(area_.height));
        resolveState.viewportCount = 1;
        resolveState.scissorRects[0] = ScissorRect::fromSize(area_.width, area_.height);
        resolveState.scissorRectCount = 1;
        resolvePass->setRenderState(resolveState);
        DrawArguments resolveArgs;
        resolveArgs.vertexCount = 3;
        resolvePass->draw(resolveArgs);
        resolvePass->end();
        encoder->setTextureState(depth_, ResourceState::DepthWrite);
        encoder->setTextureState(hdrColor_, ResourceState::ResolveDestination);
        encoder->setTextureState(rimTarget_, ResourceState::ResolveDestination);
        encoder->setTextureState(normalTarget_, ResourceState::ResolveDestination);
    } else if (runCircularPost) {
        encoder->setTextureState(postSource_, ResourceState::ShaderResource);
        encoder->setTextureState(color_, ResourceState::RenderTarget);
        RenderPassColorAttachment postColor;
        postColor.view = color_->getDefaultView();
        postColor.loadOp = LoadOp::Clear;
        postColor.storeOp = StoreOp::Store;
        RenderPassDesc postPassDesc;
        postPassDesc.colorAttachments = &postColor;
        postPassDesc.colorAttachmentCount = 1;
        auto* postPass = encoder->beginRenderPass(postPassDesc);
        IShaderObject* postRoot = postPass->bindPipeline(postPipeline_);
        const ShaderCursor postCursor(postRoot);
        const std::array<float, 4> postParams{float(area_.width), float(area_.height), 0.f, 0.f};
        check(postCursor["postParams"].setData(postParams), "bind circular post params");
        check(postCursor["postSource"].setBinding(postSource_->getDefaultView()), "bind circular post source");
        check(postCursor["surfaceSampler"].setBinding(sampler_), "bind circular post sampler");
        RenderState postState;
        postState.viewports[0] = Viewport::fromSize(float(area_.width), float(area_.height));
        postState.viewportCount = 1;
        postState.scissorRects[0] = ScissorRect::fromSize(area_.width, area_.height);
        postState.scissorRectCount = 1;
        postPass->setRenderState(postState);
        DrawArguments postArgs;
        postArgs.vertexCount = 3;
        postPass->draw(postArgs);
        postPass->end();
    }
    if (prepareHitMask) encodeHitMask(encoder);
    if (presentation) encodePresentation(encoder, presentation);
    const auto command = encoder->finish();
    auto* commandBuffer = command.get();
    SubmitDesc submit;
    submit.commandBuffers = &commandBuffer;
    submit.commandBufferCount = 1;
    if (ready) {
        submit.signalFences = &ready->fence;
        submit.signalFenceValues = &ready->value;
        submit.signalFenceCount = 1;
    }
    check(queue_->submit(submit), "submit avatar draw");
}

void Renderer::encodePresentation(ICommandEncoder* encoder, ITexture* target) const
{
    const SubresourceRange level{0, 1, 0, 1};
    encoder->copyTexture(target, level, {}, color_, level, {},
        {std::uint32_t(area_.width), std::uint32_t(area_.height), 1});
    encoder->setTextureState(target, ResourceState::Present);
}

void Renderer::encodeHitMask(ICommandEncoder* encoder)
{
    const auto words = hitMaskWordsPerRow(area_.width);
    const auto bytes = std::size_t(words) * area_.height * sizeof(std::uint32_t);
    if (!hitMaskReadback_) {
        BufferDesc packed;
        packed.size = bytes;
        packed.elementSize = sizeof(std::uint32_t);
        packed.usage = BufferUsage::UnorderedAccess | BufferUsage::CopySource;
        packed.defaultState = ResourceState::UnorderedAccess;
        check(device_->createBuffer(packed, nullptr, hitMaskWords_.writeRef()), "allocate GPU hit mask");
        BufferDesc readback;
        readback.size = bytes;
        readback.memoryType = MemoryType::ReadBack;
        readback.usage = BufferUsage::CopyDestination;
        readback.defaultState = ResourceState::CopyDestination;
        check(device_->createBuffer(readback, nullptr, hitMaskReadback_.writeRef()), "allocate hit mask readback");
    }
    auto* pack = encoder->beginComputePass();
    const ShaderCursor cursor(pack->bindPipeline(hitMaskPipeline_));
    check(cursor["hitSource"].setBinding(color_->getDefaultView()), "bind resolved hit mask source");
    check(cursor["hitWords"].setBinding(hitMaskWords_), "bind packed hit mask output");
    pack->dispatchCompute((words + 7) / 8, (area_.height + 7) / 8, 1);
    pack->end();
    encoder->copyBuffer(hitMaskReadback_, 0, hitMaskWords_, 0, bytes);
}

PixelImage Renderer::readPixels() const
{
    const auto [pixels, layout] = readColor(device_, color_);
    PixelImage image{canvasWidth_, canvasHeight_, std::vector<std::uint8_t>(std::size_t(canvasWidth_) * canvasHeight_ * 4)};
    const auto* data = static_cast<const std::uint8_t*>(pixels->getBufferPointer());
    for (int y = 0; y < area_.height; ++y) {
        const auto* row = data + y * layout.rowPitch;
        for (int x = 0; x < area_.width; ++x) {
            auto* pixel = image.rgba.data() + (std::size_t(y + area_.y) * canvasWidth_ + x + area_.x) * 4;
            const auto alpha = row[x * 4 + 3];
            for (int channel = 0; channel < 3; ++channel)
                pixel[channel] = alpha ? std::uint8_t(std::min(255, row[x * 4 + 2 - channel] * 255 / alpha)) : 0;
            pixel[3] = alpha;
        }
    }
    return image;
}

bool Renderer::updateHitMask(std::vector<std::uint32_t>& mask, bool ready) const
{
    const auto words = std::size_t(hitMaskWordsPerRow(area_.width)) * area_.height;
    const auto bytes = words * sizeof(std::uint32_t);
    const bool resized = mask.size() != words;
    mask.resize(words);
    if (!ready) check(queue_->waitOnHost(), "wait for packed hit mask");
    void* data = nullptr;
    check(device_->mapBuffer(hitMaskReadback_, CpuAccessMode::Read, &data), "map packed hit mask");
    const bool changed = resized || std::memcmp(mask.data(), data, bytes) != 0;
    if (changed) std::memcpy(mask.data(), data, bytes);
    check(device_->unmapBuffer(hitMaskReadback_), "unmap packed hit mask");
    return changed;
}

void Renderer::copyPremultiplied(std::uint8_t* destination, int width, int height,
    int offsetX, int offsetY, int fullWidth, int fullHeight) const
{
    const auto [pixels, layout] = readColor(device_, color_);
    const auto* data = static_cast<const std::uint8_t*>(pixels->getBufferPointer());
    for (int y = 0; y < height; ++y) {
        const auto* source = data + std::size_t((y + offsetY) * area_.height / fullHeight) * layout.rowPitch;
        auto* output = destination + std::size_t(y) * width * 4;
        if (fullWidth == area_.width) {
            std::memcpy(output, source + offsetX * 4, std::size_t(width) * 4);
        } else {
            for (int x = 0; x < width; ++x)
                std::memcpy(output + x * 4, source + (x + offsetX) * area_.width / fullWidth * 4, 4);
        }
    }
}
}
