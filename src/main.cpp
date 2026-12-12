#include "desktop/desktop.h"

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
template <typename Matches>
fs::path findInAncestors(fs::path directory, const fs::path& relative, Matches matches)
{
    while (!directory.empty()) {
        const auto candidate = directory / relative;
        if (matches(candidate)) return candidate;
        const auto parent = directory.parent_path();
        if (parent == directory) break;
        directory = parent;
    }
    return {};
}

fs::path findAssets(const zzz::CharacterSpec& character, const fs::path& directory)
{
    const auto defaultGlb = character.outfit(character.defaultOutfitIndex).glbFilename;
    const auto assets = findInAncestors(directory, "assets", [&](const fs::path& candidate) {
        return fs::is_regular_file(character.seatedModelsDir(candidate) / defaultGlb) ||
            fs::is_regular_file(character.classroomModelsDir(candidate) / defaultGlb);
    });
    if (!assets.empty()) return assets;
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

fs::path findStandingAssets(const zzz::CharacterSpec& character, const fs::path& directory, const fs::path& assets)
{
    if (!assets.empty()) {
        const auto bundled = character.standingModelsDir(assets);
        if (hasStandingAssets(character, bundled)) return bundled;
    }
    return findInAncestors(directory, "out/standing", [&](const fs::path& candidate) {
        return hasStandingAssets(character, candidate);
    });
}

fs::path findUnifiedAssets(const zzz::CharacterSpec& character, const fs::path& directory, const fs::path& assets)
{
    if (!assets.empty()) {
        const auto bundled = character.classroomModelsDir(assets);
        if (zzz::hasUnifiedAssets(character, bundled)) return bundled;
    }
    return findInAncestors(directory, "out/classroom-live", [&](const fs::path& candidate) {
        return zzz::hasUnifiedAssets(character, candidate);
    });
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
        bool stockings = true, springs = true;
        std::optional<bool> perspectiveOverride, watermelonHelmetOverride;
        auto smoke = zzz::DesktopCheck::none;
        fs::path assets, standingAssets, unifiedAssets, output, cameraOutput, dataDirectory;
        std::optional<double> renderTime;
        std::optional<int> renderWidth, renderHeight, benchmarkFrames, fpsLimit;
        std::wstring_view characterId;
        std::wstring_view pose, outfit;
        for (int i = 1; i < argc; ++i) {
            const std::wstring_view arg = argv[i];
            if (arg == L"--assets" && i + 1 < argc) assets = argv[++i];
            else if (arg == L"--standing-assets" && i + 1 < argc) standingAssets = argv[++i];
            else if (arg == L"--unified-assets" && i + 1 < argc) unifiedAssets = argv[++i];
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
            else if (arg == L"--seat-smoke") smoke = zzz::DesktopCheck::seat;
            else if (arg == L"--voice-smoke") smoke = zzz::DesktopCheck::voice;
            else if (arg == L"--agent-smoke") smoke = zzz::DesktopCheck::agent;
            else if (arg == L"--stockings-off") stockings = false;
            else if (arg == L"--springs-off") springs = false;
            else if (arg == L"--perspective") perspectiveOverride = true;
            else if (arg == L"--ortho") perspectiveOverride = false;
            else if (arg == L"--watermelon-helmet") watermelonHelmetOverride = true;
            else if (arg == L"--no-watermelon-helmet") watermelonHelmetOverride = false;
            else if (arg == L"--help") {
                std::printf("zzz-ellen-desktop-pet [--character %s] [--assets <folder>] "
                    "[--outfit <id>] [--pose seated|standing|drag] [--standing-assets <folder>] "
                    "[--unified-assets <folder>] [--perspective|--ortho] "
                    "[--watermelon-helmet|--no-watermelon-helmet] "
                    "[--render output.png] [--render-time seconds] [--render-width px] [--render-height px] "
                    "[--benchmark-frames count] [--camera-output camera.json] "
                    "[--data-dir <folder>] [--fps limit] "
                    "[--window-smoke|--seat-smoke|--voice-smoke|--agent-smoke] "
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
        if (pose == L"drag" && (output.empty() || windowSmoke))
            throw std::runtime_error("--pose drag requires an offscreen avatar render.");
        if (!cameraOutput.empty() && output.empty())
            throw std::runtime_error("--camera-output requires --render.");
        if (renderTime && (output.empty() || windowSmoke))
            throw std::runtime_error("--render-time requires an offscreen render.");
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const auto folder = zzz::executablePath().parent_path();
        if (assets.empty()) assets = findAssets(character, folder);
        if (unifiedAssets.empty()) unifiedAssets = findUnifiedAssets(character, folder, assets);
        if (!unifiedAssets.empty() && !zzz::hasUnifiedAssets(character, unifiedAssets))
            throw std::runtime_error("The unified asset folder must contain outfit GLBs or Classroom.glb.");
        if (smoke == zzz::DesktopCheck::seat && unifiedAssets.empty())
            throw std::runtime_error("Missing unified stand/sit assets under assets/" + std::string(character.id) +
                "/models/classroom.");
        const bool desktop = output.empty() || windowSmoke;
        const auto profile = !desktop || (windowSmoke && dataDirectory.empty())
            ? zzz::ProfilePaths{}
            : zzz::desktopProfile(character, std::move(dataDirectory));
        auto settings = zzz::loadDesktopSettings(character, profile);
        if (perspectiveOverride) settings.avatarPerspective = *perspectiveOverride;
        if (watermelonHelmetOverride) settings.watermelonHelmet = *watermelonHelmetOverride;
        if (fpsLimit) {
            settings.frameRateLimit = std::clamp(*fpsLimit,
                zzz::DesktopSettings::minFrameRate, zzz::DesktopSettings::maxFrameRate);
        }
        const std::size_t selected = outfitOverride.value_or(settings.outfit);
        if (standingAssets.empty() && (desktop || pose == L"standing" || pose == L"drag"))
            standingAssets = findStandingAssets(character, folder, assets);
        if (!standingAssets.empty() && !hasStandingAssets(character, standingAssets))
            throw std::runtime_error("The standing asset folder is missing required outfit GLBs.");
        if (pose.empty()) pose =
            (output.empty() && !windowSmoke && (!unifiedAssets.empty() || !standingAssets.empty()) ? L"standing" : L"seated");
        if (!springs && (desktop || pose == L"seated"))
            throw std::runtime_error("--springs-off requires an offscreen standing or pickup frame.");
        const bool useUnifiedScene = !unifiedAssets.empty() && pose != L"drag" && springs;
        if (!useUnifiedScene && pose != L"seated" && standingAssets.empty())
            throw std::runtime_error("Missing standing assets. Supply the outfit GLBs in assets/ellen/models/standing or pass --standing-assets <folder>.");
        auto scene = useUnifiedScene
            ? zzz::loadUnifiedScene(character, unifiedAssets, selected, assets)
            : zzz::loadCharacterScene(character, assets, selected, pose == L"seated" ? fs::path{} : standingAssets);
        std::printf("Loaded %s (%.*s): %zu primitives, %zu base color textures\n",
            useUnifiedScene ? "UnifiedStandSeat" : std::string(character.id).c_str(),
            int(character.outfit(selected).id.size()), character.outfit(selected).id.data(),
            scene.primitives.size(), scene.images.size() - 1);
        const int initialWidth = renderWidth.value_or(useUnifiedScene ? 768 : 480);
        const int initialHeight = renderHeight.value_or(useUnifiedScene ? 768 : 600);
        zzz::Renderer renderer(scene, folder / "ellen.slang", initialWidth, initialHeight, stockings);
        renderer.setAvatarPerspective(settings.avatarPerspective);
        renderer.setWatermelonHelmet(settings.watermelonHelmet);
        scene.setWatermelonHelmet(settings.watermelonHelmet);
        std::optional<zzz::Scene> standingOverlayScene;
        std::optional<zzz::ActorOverlay> standingOverlay;
        if (useUnifiedScene) {
            const bool renderStandingIdle = !desktop && pose == L"standing" && !standingAssets.empty() &&
                (!renderTime || *renderTime == 0.0 || *renderTime >= zzz::Scene::seatTransitionDuration);
            const double transition = pose == L"seated"
                ? zzz::Scene::seatTransitionDuration
                : (renderStandingIdle ? 0.0 : std::clamp(renderTime.value_or(0.0), 0.0, zzz::Scene::seatTransitionDuration));
            const double idleTime = renderTime.value_or(pose == L"seated" ? zzz::Scene::seatTransitionDuration : 0.0);
            scene.animateSeatTransition(transition, idleTime);
            if (renderStandingIdle) {
                standingOverlayScene.emplace(zzz::loadCharacterScene(character, assets, selected, standingAssets));
                const auto overlayGpu = renderer.addScene(*standingOverlayScene);
                const auto offset = scene.standingRootOffset();
                float standingYaw = 0.f;
                if (const auto& cam = scene.unifiedCamera()) {
                    standingYaw = std::atan2(cam->position[0] - offset[0], cam->position[2] - offset[2]);
                }
                standingOverlayScene->setWatermelonHelmet(settings.watermelonHelmet);
                standingOverlayScene->setStandingPlacement(offset, standingYaw);
                standingOverlayScene->animateStanding(renderTime.value_or(0.0), {}, {}, springs);
                standingOverlay = zzz::ActorOverlay{&*standingOverlayScene, overlayGpu, true};
            }
            renderer.render(&scene, 0, false, false, nullptr, {}, standingOverlay);
        } else {
            if (pose == L"seated") {
                if (renderTime || settings.watermelonHelmet) scene.animateSeated(renderTime.value_or(0.0));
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
            renderer.render(renderTime || pose != L"seated" || settings.watermelonHelmet ? &scene : nullptr);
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
                if (useUnifiedScene) scene.animateSeatTransition(std::min(t, zzz::Scene::seatTransitionDuration), f / 60.0);
                else if (pose == L"seated") scene.animateSeated(f / 60.0);
                else scene.animateStanding(f / 60.0);
                const auto t1 = Clock::now();
                renderer.render(&scene, 0, false, false, nullptr, {});
                const auto t2 = Clock::now();
                renderer.queue()->waitOnHost();
                const auto t3 = Clock::now();
                cpuAnimateMsSum += std::chrono::duration<double, std::milli>(t1 - t0).count();
                cpuSubmitMsSum += std::chrono::duration<double, std::milli>(t2 - t1).count();
                gpuWaitMsSum += std::chrono::duration<double, std::milli>(t3 - t2).count();
            }
            const double totalMs = std::chrono::duration<double, std::milli>(Clock::now() - benchStart).count();
            std::printf("Benchmark (avatar-unified %dx%d, %d frames): avg total=%.3f ms (%.1f FPS) | CPU animate=%.3f ms, CPU encode+submit=%.3f ms, GPU sync wait=%.3f ms\n",
                initialWidth, initialHeight, count,
                totalMs / count, 1000.0 * count / totalMs,
                cpuAnimateMsSum / count, cpuSubmitMsSum / count, gpuWaitMsSum / count);
            if (output.empty() && !windowSmoke) return 0;
        }
        const auto pixels = renderer.readPixels();
        validateAlpha(pixels);
        if (!output.empty()) {
            zzz::writePng(output, pixels);
            if (!cameraOutput.empty()) renderer.writeCamera(cameraOutput);
            if (!windowSmoke) return 0;
        }
        return zzz::showDesktop(character, renderer, std::move(scene), assets, standingAssets, pose == L"seated",
            profile, settings, smoke, unifiedAssets);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ZZZ-Ellen-DesktopPet: %s\n", error.what());
        return 1;
    }
}
