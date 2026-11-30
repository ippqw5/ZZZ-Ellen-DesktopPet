#include "renderer.h"
#include "camera.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <stdexcept>

namespace zzz {
using namespace DirectX;

namespace {
std::array<float, 4> projection(FXMVECTOR axis, float scale, float center)
{
    XMFLOAT3 direction;
    XMStoreFloat3(&direction, axis * scale);
    return {direction.x, direction.y, direction.z, -center * scale};
}

float projectPlane(const std::array<float, 3>& p, const std::array<float, 4>& plane)
{
    return p[0] * plane[0] + p[1] * plane[1] + p[2] * plane[2] + plane[3];
}

struct ScreenBounds {
    float left = std::numeric_limits<float>::infinity(), right = -left;
    float bottom = left, top = -left;

    void include(float minX, float maxX, float minY, float maxY)
    {
        left = std::min(left, minX);
        right = std::max(right, maxX);
        bottom = std::min(bottom, minY);
        top = std::max(top, maxY);
    }

    RenderArea pixels(int width, int height, int padding, float margin = 0.f) const
    {
        const int padX = std::max(padding, int(std::ceil((right - left) * width * margin * .25f)));
        const int padY = std::max(padding, int(std::ceil((top - bottom) * height * margin * .25f)));
        const int leftPixel = int(std::floor((left + 1) * width * .5f)) - padX;
        const int topPixel = int(std::floor((1 - top) * height * .5f)) - padY;
        // Keep derivative quads aligned with the uncropped viewport.
        const int x = std::clamp(leftPixel, 0, width - 1) & ~1;
        const int y = std::clamp(topPixel, 0, height - 1) & ~1;
        const int endX = std::clamp(int(std::ceil((right + 1) * width * .5f)) + padX, x + 1, width);
        const int endY = std::clamp(int(std::ceil((1 - bottom) * height * .5f)) + padY, y + 1, height);
        return {x, y, endX - x, endY - y};
    }
};

std::pair<float, float> projectBounds(const Bounds& bounds, const std::array<float, 4>& plane)
{
    float low = plane[3], high = plane[3];
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto a = bounds.minimum[axis] * plane[axis], b = bounds.maximum[axis] * plane[axis];
        low += std::min(a, b);
        high += std::max(a, b);
    }
    return {low, high};
}

ScreenBounds projectedBounds(const Bounds& bounds, const std::array<float, 4>& right,
    const std::array<float, 4>& up)
{
    const auto [minX, maxX] = projectBounds(bounds, right);
    const auto [minY, maxY] = projectBounds(bounds, up);
    return {minX, maxX, minY, maxY};
}

void includeVertices(ScreenBounds& bounds, const Primitive& primitive,
    const std::array<float, 4>& right, const std::array<float, 4>& up)
{
    for (const auto& vertex : primitive.vertices) {
        const auto x = projectPlane(vertex.position, right);
        const auto y = projectPlane(vertex.position, up);
        bounds.include(x, x, y, y);
    }
}

ScreenBounds projectedBoundsPerspective(const Bounds& bounds, const std::array<float, 4>& right,
    const std::array<float, 4>& up, const std::array<float, 4>& clipW)
{
    ScreenBounds out;
    for (float x : {bounds.minimum[0], bounds.maximum[0]})
        for (float y : {bounds.minimum[1], bounds.maximum[1]})
            for (float z : {bounds.minimum[2], bounds.maximum[2]}) {
                const std::array<float, 3> p{x, y, z};
                const float w = std::max(0.1f, projectPlane(p, clipW));
                const float sx = projectPlane(p, right) / w;
                const float sy = projectPlane(p, up) / w;
                out.include(sx, sx, sy, sy);
            }
    return out;
}

void includeVerticesPerspective(ScreenBounds& bounds, const Primitive& primitive,
    const std::array<float, 4>& right, const std::array<float, 4>& up, const std::array<float, 4>& clipW)
{
    for (const auto& vertex : primitive.vertices) {
        const float w = std::max(0.1f, projectPlane(vertex.position, clipW));
        const float x = projectPlane(vertex.position, right) / w;
        const float y = projectPlane(vertex.position, up) / w;
        bounds.include(x, x, y, y);
    }
}
} // namespace

void Renderer::resize(int width, int height, std::optional<std::size_t> cropScene, bool pickup,
    std::optional<std::size_t> pairedCropScene)
{
    if (canvasWidth_ != width || canvasHeight_ != height) {
        canvasWidth_ = width;
        canvasHeight_ = height;
        for (auto& scene : scenes_) fitCamera(scene);
    }
    if (!cropScene) {
        resizeTargets({0, 0, width, height});
        return;
    }
    const auto scale = [](const std::array<float, 4>& axis) {
        return std::hypot(axis[0], axis[1], axis[2]);
    };
    ScreenBounds bounds;
    const auto include = [&](std::size_t index) {
        const auto& scene = scenes_.at(index);
        const auto scaleX = scale(scene.right), scaleY = scale(scene.up);
        const auto project = [&](const Bounds& extent) {
            float minX = extent.minimum[0] * scaleX + scene.right[3];
            float maxX = extent.maximum[0] * scaleX + scene.right[3];
            float minY = extent.minimum[1] * scaleY + scene.up[3];
            float maxY = extent.maximum[1] * scaleY + scene.up[3];
            if (avatarPerspective_) {
                const float boost = scene.avatarPerspNearBoost;
                const float shrink = scene.avatarPerspFarScale;
                minX = std::min(minX * boost, minX * shrink);
                maxX = std::max(maxX * boost, maxX * shrink);
                minY = std::min(minY * boost, minY * shrink);
                maxY = std::max(maxY * boost, maxY * shrink);
            }
            bounds.include(minX, maxX, minY, maxY);
        };
        project(scene.idleCoverage);
        if (pickup) project(scene.pickupCoverage);
    };
    include(*cropScene);
    if (pairedCropScene) include(*pairedCropScene);
    resizeTargets(bounds.pixels(width, height, 2, .05f));
}

void Renderer::coverPose(const Scene& pose, std::size_t scene)
{
    if (area_ == RenderArea{0, 0, canvasWidth_, canvasHeight_}) return;
    const auto& camera = scenes_.at(scene);
    ScreenBounds outside;
    bool needsGrowth = false;
    const int pad = avatarPerspective_ ? 4 : 2;
    for (const auto& primitive : pose.primitives) {
        if (!primitive.animated || primitive.sharedVertices || primitive.classroomOnly ||
            (primitive.seatedOnly && !pose.showSeatedProps()))
            continue;
        const auto estimate = avatarPerspective_
            ? projectedBoundsPerspective(primitive.bounds, camera.avatarPerspRight, camera.avatarPerspUp, camera.avatarPerspClipW)
            : projectedBounds(primitive.bounds, camera.right, camera.up);
        if (area_.contains(estimate.pixels(canvasWidth_, canvasHeight_, pad))) continue;
        needsGrowth = true;
        if (avatarPerspective_)
            includeVerticesPerspective(outside, primitive, camera.avatarPerspRight, camera.avatarPerspUp, camera.avatarPerspClipW);
        else
            includeVertices(outside, primitive, camera.right, camera.up);
    }
    if (!needsGrowth) return;
    const auto needed = outside.pixels(canvasWidth_, canvasHeight_, pad);
    if (area_.contains(needed)) return;
    const auto left = std::min(area_.x, needed.x);
    const auto top = std::min(area_.y, needed.y);
    const auto right = std::max(area_.x + area_.width, needed.x + needed.width);
    const auto bottom = std::max(area_.y + area_.height, needed.y + needed.height);
    resizeTargets({left, top, right - left, bottom - top});
}

void Renderer::fitCamera(SceneBuffers& scene) const
{
    const auto [eye, right, up] = CameraAxes{};
    const auto& lo = scene.extents.minimum;
    const auto& hi = scene.extents.maximum;
    const auto& shared = scene.sharedFraming;
    const float aspect = float(std::max(1, canvasWidth_)) / float(std::max(1, canvasHeight_));
    const float spanX = shared ? shared->width : hi[0] - lo[0];
    const float spanY = shared ? shared->height : hi[1] - lo[1];
    const float centerY = shared ? scene.floor + shared->centerAboveFloor : (hi[1] + lo[1]) * .5f;
    const float viewHeight = 1.14f * std::max(spanY, spanX / aspect);
    const float centerX = (hi[0] + lo[0]) * .5f;
    const float centerZ = (hi[2] + lo[2]) * .5f;
    scene.right = projection(right, 2 / (viewHeight * aspect), centerX);
    scene.up = projection(up, 2 / viewHeight, centerY);
    scene.towardEye = projection(eye, 1, centerZ);

    // Mid-telephoto portrait perspective (28 deg vFOV) anchored near the character body plane
    // so toggling Ortho <-> Perspective preserves character height and 150% window headroom.
    const float perspTargetZ = shared ? shared->centerZ : (lo[2] * 0.28f + hi[2] * 0.72f);
    constexpr float avatarFovRad = XMConvertToRadians(28.f);
    const float yScale = 1.f / std::tan(avatarFovRad * 0.5f);
    const float xScale = yScale / aspect;
    const float distance = viewHeight * 0.5f * yScale;
    const XMVECTOR camPosV = right * centerX + up * centerY + eye * (perspTargetZ + distance);
    const XMVECTOR fwd = -eye;
    constexpr float zNear = 0.25f, zFar = 25.0f;
    constexpr float zA = zFar / (zFar - zNear);
    constexpr float zB = -zNear * zA;
    XMFLOAT3 r3{}, u3{}, f3{}, p3{};
    XMStoreFloat3(&r3, right);
    XMStoreFloat3(&u3, up);
    XMStoreFloat3(&f3, fwd);
    XMStoreFloat3(&p3, camPosV);
    const float posRight = XMVectorGetX(XMVector3Dot(camPosV, right));
    const float posUp = XMVectorGetX(XMVector3Dot(camPosV, up));
    const float posFwd = XMVectorGetX(XMVector3Dot(camPosV, fwd));
    scene.avatarPerspRight = {r3.x * xScale, r3.y * xScale, r3.z * xScale, -posRight * xScale};
    scene.avatarPerspUp = {u3.x * yScale, u3.y * yScale, u3.z * yScale, -posUp * yScale};
    scene.avatarPerspTowardEye = {f3.x * zA, f3.y * zA, f3.z * zA, -posFwd * zA + zB};
    scene.avatarPerspClipW = {f3.x, f3.y, f3.z, -posFwd};
    scene.avatarCameraPos = {p3.x, p3.y, p3.z, distance};
    const float nearOffset = std::max(0.f, hi[2] - perspTargetZ);
    const float farOffset = std::max(0.f, perspTargetZ - lo[2]);
    scene.avatarPerspNearBoost = distance / std::max(0.5f, distance - nearOffset);
    scene.avatarPerspFarScale = distance / (distance + farOffset);
    if (scene.classroomCamera)
        fitClassroomCamera(scene, *scene.classroomCamera, true);
}

void Renderer::setClassroomCameraDistance(float distance)
{
    classroomCameraDistance_ = std::clamp(distance, 0.55f, 1.25f);
    for (auto& scene : scenes_) {
        if (scene.classroomCamera)
            fitClassroomCamera(scene, *scene.classroomCamera, true);
    }
}

void Renderer::fitClassroomCamera(SceneBuffers& scene, const ClassroomCamera& camera, bool circularVignette) const
{
    float xScale = 1.f, yScale = 1.f;
    if (circularVignette) {
        // Isotropic physical-pixel framing: 1m horizontally and 1m vertically map to equal pixels.
        const float w = float(std::max(1, area_.width));
        const float h = float(std::max(1, area_.height));
        const float minDim = std::min(w, h);
        xScale = camera.focalBySensorWidth * (minDim / w);
        yScale = camera.focalBySensorWidth * (minDim / h);
    } else {
        const float aspect = float(std::max(1, canvasWidth_)) / float(std::max(1, canvasHeight_));
        const float fit = std::min(1.f, aspect / camera.referenceAspect);
        xScale = camera.focalBySensorWidth * fit;
        yScale = xScale * aspect;
    }
    constexpr float zNear = 0.25f, zFar = 25.0f;
    constexpr float zA = zFar / (zFar - zNear);
    constexpr float zB = -zNear * zA;

    const auto dot3 = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const std::array<float, 3> subject{
        (scene.worldBounds.minimum[0] + scene.worldBounds.maximum[0]) * 0.5f,
        (scene.worldBounds.minimum[1] + scene.worldBounds.maximum[1]) * 0.5f,
        (scene.worldBounds.minimum[2] + scene.worldBounds.maximum[2]) * 0.5f};
    const std::array<float, 3> toSubject{
        subject[0] - camera.position[0],
        subject[1] - camera.position[1],
        subject[2] - camera.position[2]};
    const float baseDepth = std::max(0.8f, dot3(toSubject, camera.forward));
    const float dolly = baseDepth * (1.f - classroomCameraDistance_);
    const std::array<float, 3> camPos{
        camera.position[0] + camera.forward[0] * dolly,
        camera.position[1] + camera.forward[1] * dolly,
        camera.position[2] + camera.forward[2] * dolly};

    const float posRight = dot3(camPos, camera.right);
    const float posUp = dot3(camPos, camera.up);
    const float posFwd = dot3(camPos, camera.forward);

    scene.perspRight = {camera.right[0] * xScale, camera.right[1] * xScale, camera.right[2] * xScale, -posRight * xScale};
    scene.perspUp = {camera.up[0] * yScale, camera.up[1] * yScale, camera.up[2] * yScale, -posUp * yScale};
    scene.perspTowardEye = {camera.forward[0] * zA, camera.forward[1] * zA, camera.forward[2] * zA, -posFwd * zA + zB};
    scene.perspClipW = {camera.forward[0], camera.forward[1], camera.forward[2], -posFwd};
    const float effDepth = std::max(0.5f, baseDepth * classroomCameraDistance_);
    const float orthoDepth = std::max(0.5f, effDepth - 0.20f);
    const float orthoX = xScale / orthoDepth;
    const float orthoY = yScale / orthoDepth;
    const float subjEye = -dot3(subject, camera.forward);
    scene.classroomOrthoRight = {camera.right[0] * orthoX, camera.right[1] * orthoX, camera.right[2] * orthoX, -posRight * orthoX};
    scene.classroomOrthoUp = {camera.up[0] * orthoY, camera.up[1] * orthoY, camera.up[2] * orthoY, -posUp * orthoY};
    scene.classroomOrthoTowardEye = {-camera.forward[0], -camera.forward[1], -camera.forward[2], -subjEye};
    scene.cameraPos = {camPos[0], camPos[1], camPos[2], effDepth};
}

void Renderer::shareFraming(std::size_t first, std::size_t second)
{
    auto& a = scenes_.at(first);
    auto& b = scenes_.at(second);
    const auto width = [](const SceneBuffers& scene) { return scene.extents.maximum[0] - scene.extents.minimum[0]; };
    const float bottom = std::min(a.extents.minimum[1] - a.floor, b.extents.minimum[1] - b.floor);
    const float top = std::max(a.extents.maximum[1] - a.floor, b.extents.maximum[1] - b.floor);
    const float farZ = std::min(a.extents.minimum[2], b.extents.minimum[2]);
    const float nearZ = std::max(a.extents.maximum[2], b.extents.maximum[2]);
    a.sharedFraming = b.sharedFraming = Framing{std::max(width(a), width(b)), top - bottom, (top + bottom) * .5f,
        farZ * 0.28f + nearZ * 0.72f};
    Bounds sharedWorld = a.worldBounds;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        sharedWorld.minimum[axis] = std::min(sharedWorld.minimum[axis], b.worldBounds.minimum[axis]);
        sharedWorld.maximum[axis] = std::max(sharedWorld.maximum[axis], b.worldBounds.maximum[axis]);
    }
    a.worldBounds = b.worldBounds = sharedWorld;
    fitCamera(a);
    fitCamera(b);
}

std::array<float, 3> Renderer::projectHead(const HeadTarget& head, std::size_t scene, bool classroomBackground) const
{
    const auto& buffers = scenes_.at(scene);
    const bool hasUnifiedCam = buffers.classroomCamera.has_value();
    const bool usePersp = hasUnifiedCam ? (classroomBackground || avatarPerspective_) : avatarPerspective_;
    const auto& right = hasUnifiedCam
        ? (usePersp ? buffers.perspRight : buffers.classroomOrthoRight)
        : (usePersp ? buffers.avatarPerspRight : buffers.right);
    const auto& up = hasUnifiedCam
        ? (usePersp ? buffers.perspUp : buffers.classroomOrthoUp)
        : (usePersp ? buffers.avatarPerspUp : buffers.up);
    const float w = hasUnifiedCam
        ? (usePersp ? std::max(0.1f, projectPlane(head.center, buffers.perspClipW)) : 1.f)
        : (usePersp ? std::max(0.1f, projectPlane(head.center, buffers.avatarPerspClipW)) : 1.f);
    const float zoom = std::hypot(right[0], right[1], right[2]) / w;
    return {(projectPlane(head.center, right) / w + 1.f) * canvasWidth_ * .5f,
        (1.f - projectPlane(head.center, up) / w) * canvasHeight_ * .5f,
        head.radius * zoom * canvasWidth_ * .5f};
}

void Renderer::writeCamera(const std::filesystem::path& path, std::size_t scene) const
{
    const auto& buffers = scenes_.at(scene);
    std::ofstream file(path);
    file << std::setprecision(std::numeric_limits<float>::max_digits10);
    const auto vector = [&file](const std::array<float, 4>& v) {
        file << '[' << v[0] << ',' << v[1] << ',' << v[2] << ',' << v[3] << ']';
    };
    file << "{\n  \"width\":" << canvasWidth_ << ",\n  \"height\":" << canvasHeight_ << ",\n  \"right\":";
    vector(buffers.right);
    file << ",\n  \"up\":";
    vector(buffers.up);
    file << ",\n  \"towardEye\":";
    vector(buffers.towardEye);
    file << "\n}\n";
    if (!file) throw std::runtime_error("Could not write camera: " + path.string());
}

} // namespace zzz
