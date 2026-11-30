#include "desktop.h"

#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace fs = std::filesystem;
namespace {
fs::path findAssets(const zzz::CharacterSpec& character, fs::path directory)
{
    const auto defaultGlb = character.outfit(character.defaultOutfitIndex).glbFilename;
    while (!directory.empty()) {
        const auto localAssets = directory / "assets";
        if (fs::is_regular_file(character.seatedModelsDir(localAssets) / defaultGlb) ||
            fs::is_regular_file(character.classroomModelsDir(localAssets) / defaultGlb))
            return localAssets;
        const auto parent = directory.parent_path();
        if (parent == directory) break;
        directory = parent;
    }
    throw std::runtime_error("Missing assets folder for " + std::string(character.id) +
        ". Place assets under assets/" + std::string(character.id) + "/ or pass --assets <folder>.");
}

bool hasStandingAssets(const zzz::CharacterSpec& character, const fs::path& directory)
{
    if (character.outfits.empty()) return false;
    for (const auto& outfit : character.outfits)
        if (!fs::is_regular_file(directory / outfit.glbFilename)) return false;
    return true;
}

fs::path findStandingAssets(const zzz::CharacterSpec& character, fs::path directory, const fs::path& assets)
{
    if (!assets.empty()) {
        const auto bundled = character.standingModelsDir(assets);
        if (hasStandingAssets(character, bundled)) return bundled;
    }
    while (!directory.empty()) {
        const auto candidate = directory / "out/standing";
        if (hasStandingAssets(character, candidate)) return candidate;
        const auto parent = directory.parent_path();
        if (parent == directory) break;
        directory = parent;
    }
    return {};
}

fs::path findClassroomAssets(const zzz::CharacterSpec& character, fs::path directory, const fs::path& assets)
{
    if (!assets.empty()) {
        const auto bundled = character.classroomModelsDir(assets);
        if (zzz::hasClassroomAssets(character, bundled)) return bundled;
    }
    while (!directory.empty()) {
        const auto candidate = directory / "out/classroom-live";
        if (zzz::hasClassroomAssets(character, candidate)) return candidate;
        const auto parent = directory.parent_path();
        if (parent == directory) break;
        directory = parent;
    }
    return {};
}

void validateAlpha(const zzz::PixelImage& image)
{
    unsigned transparent = 0, semitransparent = 0, opaque = 0;
    for (std::size_t i = 3; i < image.rgba.size(); i += 4) {
        const auto alpha = image.rgba[i];
        if (alpha == 0) ++transparent;
        else if (alpha == 255) ++opaque;
        else ++semitransparent;
    }
    if (transparent < 1000 || opaque < 1000 || semitransparent < 50)
        throw std::runtime_error("Rendered image should contain transparent, antialiased and solid pixels");
    std::printf("Alpha pixels: %u transparent, %u partial, %u opaque\n", transparent, semitransparent, opaque);
}

void validateOpaqueClassroom(const zzz::PixelImage& image)
{
    unsigned opaque = 0, nonzeroAlpha = 0, varied = 0;
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        if (image.rgba[i + 3] == 255) ++opaque;
        if (image.rgba[i + 3] > 0) ++nonzeroAlpha;
        if (image.rgba[i] != image.rgba[0] || image.rgba[i + 1] != image.rgba[1] || image.rgba[i + 2] != image.rgba[2])
            ++varied;
    }
    std::printf("Classroom frame: %dx%d (%u opaque, %u nonzero-alpha, %u varied pixels)\n",
        image.width, image.height, opaque, nonzeroAlpha, varied);
    if (nonzeroAlpha * 4 != image.rgba.size() || varied < 10000)
        throw std::runtime_error("Rendered classroom frame should be opaque and contain 3D scene detail");
}
}

int wmain(int argc, wchar_t** argv)
{
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN &&
        AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* stream = nullptr;
        freopen_s(&stream, "CONOUT$", "w", stdout);
        freopen_s(&stream, "CONOUT$", "w", stderr);
        SetConsoleOutputCP(CP_UTF8);
        setvbuf(stdout, nullptr, _IONBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
    }
    try {
        bool stockings = true, springs = true, classroom = false, noVignette = false;
        std::optional<bool> perspectiveOverride;
        auto smoke = zzz::DesktopCheck::none;
        fs::path assets, standingAssets, classroomAssets, output, cameraOutput, dataDirectory;
        std::optional<double> renderTime;
        std::optional<float> classroomDistanceOverride;
        std::optional<int> renderWidth, renderHeight, benchmarkFrames, fpsLimit;
        std::wstring_view characterId;
        std::wstring_view pose, outfit;
        for (int i = 1; i < argc; ++i) {
            const std::wstring_view arg = argv[i];
            if (arg == L"--assets" && i + 1 < argc) assets = argv[++i];
            else if (arg == L"--standing-assets" && i + 1 < argc) standingAssets = argv[++i];
            else if (arg == L"--classroom-assets" && i + 1 < argc) classroomAssets = argv[++i];
            else if (arg == L"--classroom") classroom = true;
            else if (arg == L"--no-vignette") noVignette = true;
            else if (arg == L"--data-dir" && i + 1 < argc) dataDirectory = argv[++i];
            else if (arg == L"--character" && i + 1 < argc) characterId = argv[++i];
            else if (arg == L"--outfit" && i + 1 < argc) outfit = argv[++i];
            else if (arg == L"--pose" && i + 1 < argc) pose = argv[++i];
            else if (arg == L"--render" && i + 1 < argc) output = argv[++i];
            else if (arg == L"--camera-output" && i + 1 < argc) cameraOutput = argv[++i];
            else if (arg == L"--render-time" && i + 1 < argc) {
                const std::wstring value = argv[++i];
                std::size_t read = 0;
                const double seconds = std::stod(value, &read);
                if (read != value.size() || !std::isfinite(seconds) || seconds < 0)
                    throw std::runtime_error("--render-time requires a nonnegative number of seconds.");
                renderTime = seconds;
            }
            else if (arg == L"--render-width" && i + 1 < argc) renderWidth = std::stoi(argv[++i]);
            else if (arg == L"--render-height" && i + 1 < argc) renderHeight = std::stoi(argv[++i]);
            else if (arg == L"--benchmark-frames" && i + 1 < argc) benchmarkFrames = std::stoi(argv[++i]);
            else if (arg == L"--fps" && i + 1 < argc) fpsLimit = std::stoi(argv[++i]);
            else if (arg == L"--window-smoke") smoke = zzz::DesktopCheck::window;
            else if (arg == L"--classroom-smoke") smoke = zzz::DesktopCheck::classroom;
            else if (arg == L"--voice-smoke") smoke = zzz::DesktopCheck::voice;
            else if (arg == L"--chat-smoke") smoke = zzz::DesktopCheck::chat;
            else if (arg == L"--stt-smoke") smoke = zzz::DesktopCheck::microphone;
            else if (arg == L"--stockings-off") stockings = false;
            else if (arg == L"--springs-off") springs = false;
            else if (arg == L"--perspective") perspectiveOverride = true;
            else if (arg == L"--ortho") perspectiveOverride = false;
            else if (arg == L"--classroom-distance" && i + 1 < argc) {
                const std::wstring value = argv[++i];
                std::size_t read = 0;
                const float ratio = std::stof(value, &read);
                if (read != value.size() || !std::isfinite(ratio))
                    throw std::runtime_error("--classroom-distance requires a numeric ratio.");
                classroomDistanceOverride = ratio;
            }
            else if (arg == L"--help") {
                std::printf("zzz-ellen-desktop-pet [--character %s] [--assets <folder>] "
                    "[--outfit <id>] [--pose seated|standing|drag] [--standing-assets <folder>] "
                    "[--classroom] [--no-vignette] [--classroom-assets <folder>] [--classroom-distance ratio] "
                    "[--perspective|--ortho] "
                    "[--render output.png] [--render-time seconds] [--render-width px] [--render-height px] "
                    "[--benchmark-frames count] [--camera-output camera.json] "
                    "[--data-dir <folder>] "
                    "[--window-smoke|--classroom-smoke|--voice-smoke|--chat-smoke|--stt-smoke] "
                    "[--stockings-off] [--springs-off]\n",
                    zzz::availableCharactersList().c_str());
                return 0;
            } else throw std::runtime_error("Invalid argument. Run zzz-ellen-desktop-pet --help.");
        }

        const zzz::CharacterSpec* characterPtr = characterId.empty()
            ? &zzz::defaultCharacter()
            : zzz::findCharacterWide(characterId);
        if (!characterPtr)
            throw std::runtime_error("Available characters: " + zzz::availableCharactersList() + ".");
        const auto& character = *characterPtr;

        const bool windowSmoke = smoke != zzz::DesktopCheck::none;
        std::optional<std::size_t> outfitOverride;
        if (!outfit.empty()) {
            outfitOverride = character.findOutfitIndexWide(outfit);
            if (!outfitOverride)
                throw std::runtime_error("Available outfits: " + character.availableOutfitsList() + ".");
        }
        if (!pose.empty() && pose != L"seated" && pose != L"standing" && pose != L"drag")
            throw std::runtime_error("Available poses: seated, standing, drag.");
        if (pose == L"drag" && (classroom || output.empty() || windowSmoke))
            throw std::runtime_error("--pose drag requires an offscreen avatar render.");
        if (!cameraOutput.empty() && output.empty())
            throw std::runtime_error("--camera-output requires --render.");
        if (renderTime && (output.empty() || windowSmoke))
            throw std::runtime_error("--render-time requires an offscreen render.");
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const auto folder = zzz::executablePath().parent_path();
        if (assets.empty()) assets = findAssets(character, folder);
        if (classroomAssets.empty()) classroomAssets = findClassroomAssets(character, folder, assets);
        if (!classroomAssets.empty() && !zzz::hasClassroomAssets(character, classroomAssets))
            throw std::runtime_error("The classroom asset folder must contain outfit GLBs or Classroom.glb.");
        if ((classroom || smoke == zzz::DesktopCheck::classroom) && classroomAssets.empty())
            throw std::runtime_error("Missing classroom assets under assets/" + std::string(character.id) +
                "/models/classroom. Run tools/export_classroom.py or place classroom GLBs there.");
        const bool desktop = output.empty() || windowSmoke;
        const auto profile = !desktop || (windowSmoke && dataDirectory.empty())
            ? zzz::ProfilePaths{}
            : zzz::desktopProfile(character, std::move(dataDirectory));
        auto settings = zzz::loadDesktopSettings(character, profile);
        if (perspectiveOverride) settings.avatarPerspective = *perspectiveOverride;
        if (classroomDistanceOverride) {
            settings.classroomCameraDistance = std::clamp(*classroomDistanceOverride,
                zzz::DesktopSettings::minClassroomCameraDistance,
                zzz::DesktopSettings::maxClassroomCameraDistance);
        }
        if (fpsLimit) {
            settings.frameRateLimit = std::clamp(*fpsLimit,
                zzz::DesktopSettings::minFrameRate, zzz::DesktopSettings::maxFrameRate);
        }
        const std::size_t selected = outfitOverride.value_or(settings.outfit);
        if (standingAssets.empty() && (desktop || pose == L"standing" || pose == L"drag"))
            standingAssets = findStandingAssets(character, folder, assets);
        if (!standingAssets.empty() && !hasStandingAssets(character, standingAssets))
            throw std::runtime_error("The standing asset folder is missing required outfit GLBs.");
        if (pose.empty()) pose = classroom ? L"standing" :
            (output.empty() && !windowSmoke && (!classroomAssets.empty() || !standingAssets.empty()) ? L"standing" : L"seated");
        if (!springs && (classroom || desktop || pose == L"seated"))
            throw std::runtime_error("--springs-off requires an offscreen standing or pickup frame.");
        if (classroomAssets.empty() && !classroom && pose != L"seated" && standingAssets.empty())
            throw std::runtime_error("Missing standing assets. Run the standing export in README.md.");

        const bool useUnifiedScene = !classroomAssets.empty() && pose != L"drag" && springs;
        auto scene = useUnifiedScene
            ? zzz::loadClassroomScene(character, classroomAssets, selected, assets)
            : zzz::loadCharacterScene(character, assets, selected, pose == L"seated" ? fs::path{} : standingAssets);
        std::printf("Loaded %s (%.*s): %zu primitives, %zu base color textures\n",
            useUnifiedScene ? "UnifiedStandSeat+Classroom" : std::string(character.id).c_str(),
            int(character.outfit(selected).id.size()), character.outfit(selected).id.data(),
            scene.primitives.size(), scene.images.size() - 1);
        const bool circularVignette = classroom && !noVignette;
        const int initialWidth = renderWidth.value_or(useUnifiedScene && !noVignette ? 768 : (classroom ? 1280 : 480));
        const int initialHeight = renderHeight.value_or(useUnifiedScene && !noVignette ? 768 : (classroom ? 854 : 600));
        zzz::Renderer renderer(scene, folder / "ellen.slang", initialWidth, initialHeight, stockings);
        renderer.setAvatarPerspective(settings.avatarPerspective);
        renderer.setClassroomCameraDistance(settings.classroomCameraDistance);
        std::optional<zzz::Scene> standingOverlayScene;
        std::optional<zzz::ActorOverlay> standingOverlay;
        if (useUnifiedScene) {
            const bool renderStandingIdle = !desktop && pose == L"standing" && !standingAssets.empty() &&
                (!renderTime || *renderTime == 0.0 || *renderTime >= zzz::Scene::classroomTransitionDuration);
            const double transition = pose == L"seated"
                ? zzz::Scene::classroomTransitionDuration
                : (renderStandingIdle ? 0.0 : std::clamp(renderTime.value_or(0.0), 0.0, zzz::Scene::classroomTransitionDuration));
            const double curtainTime = renderTime.value_or(pose == L"seated" ? zzz::Scene::classroomTransitionDuration : 0.0);
            scene.animateClassroom(transition, curtainTime);
            if (renderStandingIdle) {
                standingOverlayScene.emplace(zzz::loadCharacterScene(character, assets, selected, standingAssets));
                const auto overlayGpu = renderer.addScene(*standingOverlayScene);
                const auto offset = scene.standingRootOffset();
                float standingYaw = 0.f;
                if (const auto& cam = scene.classroomCamera()) {
                    standingYaw = std::atan2(cam->position[0] - offset[0], cam->position[2] - offset[2]);
                }
                standingOverlayScene->setStandingPlacement(offset, standingYaw);
                standingOverlayScene->animateStanding(renderTime.value_or(0.0), {}, {}, springs);
                standingOverlay = zzz::ActorOverlay{&*standingOverlayScene, overlayGpu, !classroom};
            }
            renderer.render(&scene, 0, classroom && noVignette, false, nullptr, {}, classroom, circularVignette, standingOverlay);
        } else {
            if (pose == L"seated") {
                if (renderTime) scene.animateSeated(*renderTime);
            } else {
                const auto time = renderTime.value_or(0);
                const auto pickup = pose == L"drag" ? zzz::PickupMotion{.initialWeight = 1.f, .held = true} : zzz::PickupMotion{};
                scene.animateStanding(time, pickup, {}, springs);
                if (!output.empty() && springs) {
                    const auto info = scene.springSummary();
                    std::printf("VRM springs: %zu groups, %zu spheres, %u contacts, skirt margin %.1f mm\n",
                        info.groups, info.colliders, info.contacts, 1000. * info.skirtMargin);
                }
            }
            renderer.render(renderTime || pose != L"seated" ? &scene : nullptr);
        }
        if (benchmarkFrames && *benchmarkFrames > 0) {
            using Clock = std::chrono::steady_clock;
            renderer.queue()->waitOnHost();
            const int count = *benchmarkFrames;
            double cpuAnimateMsSum = 0.0, cpuSubmitMsSum = 0.0, gpuWaitMsSum = 0.0;
            const auto benchStart = Clock::now();
            for (int f = 0; f < count; ++f) {
                const double t = (f % 220) <= 110 ? (f % 220) / 30.0 : (220 - (f % 220)) / 30.0;
                const auto t0 = Clock::now();
                if (useUnifiedScene) scene.animateClassroom(std::min(t, zzz::Scene::classroomTransitionDuration), f / 60.0);
                else if (pose == L"seated") scene.animateSeated(f / 60.0);
                else scene.animateStanding(f / 60.0);
                const auto t1 = Clock::now();
                renderer.render(&scene, 0, classroom && noVignette, false, nullptr, {}, classroom, circularVignette);
                const auto t2 = Clock::now();
                renderer.queue()->waitOnHost();
                const auto t3 = Clock::now();
                cpuAnimateMsSum += std::chrono::duration<double, std::milli>(t1 - t0).count();
                cpuSubmitMsSum += std::chrono::duration<double, std::milli>(t2 - t1).count();
                gpuWaitMsSum += std::chrono::duration<double, std::milli>(t3 - t2).count();
            }
            const double totalMs = std::chrono::duration<double, std::milli>(Clock::now() - benchStart).count();
            std::printf("Benchmark (%s %dx%d, %d frames): avg total=%.3f ms (%.1f FPS) | CPU animate=%.3f ms, CPU encode+submit=%.3f ms, GPU sync wait=%.3f ms\n",
                classroom ? (circularVignette ? "classroom-circle" : "classroom-rect") : "avatar-unified",
                initialWidth, initialHeight, count,
                totalMs / count, 1000.0 * count / totalMs,
                cpuAnimateMsSum / count, cpuSubmitMsSum / count, gpuWaitMsSum / count);
            if (output.empty() && !windowSmoke) return 0;
        }
        const auto pixels = renderer.readPixels();
        if (classroom && noVignette) validateOpaqueClassroom(pixels);
        else validateAlpha(pixels);
        if (!output.empty()) {
            zzz::writePng(output, pixels);
            if (!cameraOutput.empty()) renderer.writeCamera(cameraOutput);
            if (!windowSmoke) return 0;
        }
        return zzz::showDesktop(character, renderer, std::move(scene), assets, standingAssets, pose == L"seated",
            profile, settings, smoke, classroomAssets, classroom);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ZZZ-Ellen-DesktopPet: %s\n", error.what());
        return 1;
    }
}
