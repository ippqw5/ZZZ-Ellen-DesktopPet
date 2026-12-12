#include <winsock2.h>
#include <ws2tcpip.h>
#include "desktop_internal.h"

#include <dwmapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string>

namespace zzz {
void checkAnimatedHitRegion(HWND window, DesktopPlayback& playback)
{
    const auto before = playback.renderer.readPixels();
    const bool savedSeated = playback.requestedSeated;
    const double savedTransition = playback.seatTransition;
    if (playback.hasUnifiedSeat()) {
        // Sample a distinct pose along the unified stand-seat transition to verify animated silhouette hit-mask updates.
        playback.seatTransition = (savedTransition < 1.0) ? 1.65 : 0.45;
        playback.lastSeatSeconds = 2.61;
    }
    playback.move(window, 2.61);
    const auto region = CreateRectRgn(0, 0, 0, 0);
    if (!region) throw std::runtime_error("Could not create a region for the hit mask check");
    const auto kind = GetWindowRgn(window, region);
    const auto area = playback.image;
    const auto words = hitMaskWordsPerRow(area.width);
    const auto pixels = playback.renderer.readPixels();
    unsigned added = 0, removed = 0, errors = 0;
    for (int y = 0; y < pixels.height; ++y) {
        for (int x = 0; x < pixels.width; ++x) {
            const int localX = x - area.x, localY = y - area.y;
            const bool inside = localX >= 0 && localX < area.width && localY >= 0 && localY < area.height;
            const bool covered = inside &&
                ((playback.mask[std::size_t(localY) * words + localX / 32] >> (localX % 32)) & 1);
            const auto alpha = (std::size_t(y) * pixels.width + x) * 4 + 3;
            if (covered != (pixels.rgba[alpha] != 0)) ++errors;
            const auto point = playback.canvasToClient(x, y);
            if (inside && bool(PtInRegion(region, point.x, point.y)) != covered) ++errors;
            if ((before.rgba[alpha] != 0) != covered) {
                if (covered) ++added;
                else ++removed;
            }
        }
    }
    DeleteObject(region);
    if (playback.hasUnifiedSeat()) {
        playback.requestedSeated = savedSeated;
        playback.seatTransition = savedTransition;
        playback.lastSeatSeconds = 2.62;
        playback.move(window, 2.62);
    }
    if (kind == ERROR || !added || !removed || errors)
        throw std::runtime_error("The window hit mask did not follow the animated silhouette");
    std::printf("DirectComposition: animated hit region updated (%u added, %u removed pixels)\n", added, removed);
}

void checkDesktop(const DesktopPlayback& playback)
{
    const auto window = playback.avatar;
    const auto pixels = playback.renderer.readPixels();
    if (clientSize(window) != avatarClientSize)
        throw std::runtime_error("The desktop pet changed its fixed client size");
    for (int y = 0; y < pixels.height; ++y) {
        for (int x = 0; x < pixels.width; ++x) {
            if (pixels.rgba[(std::size_t(y) * pixels.width + x) * 4 + 3] == 0) continue;
            const auto point = playback.canvasToClient(x, y);
            if (point.x < 0 || point.y < 0 || point.x >= avatarClientSize.width || point.y >= avatarClientSize.height)
                throw std::runtime_error("The fixed client clipped an avatar pixel");
        }
    }
    POINT origin{};
    ClientToScreen(window, &origin);
    check(DwmFlush(), "flush composition");
    if (!playback.hitRegionSuspended && WindowFromPoint({origin.x + 1, origin.y + 1}) == window)
        throw std::runtime_error("Transparent corner intercepted input");

    const auto desktop = GetDC(nullptr);
    if (!desktop) throw std::runtime_error("Could not sample the composited desktop");
    unsigned matchingPixels = 0;
    for (int row = 0; row < pixels.height && matchingPixels < 8; row += 12) {
        for (int col = 0; col < pixels.width && matchingPixels < 8; col += 12) {
            const auto* pixel = pixels.rgba.data() + (std::size_t(row) * pixels.width + col) * 4;
            auto point = playback.canvasToClient(col, row);
            point.x += origin.x;
            point.y += origin.y;
            if (pixel[3] != 255 || WindowFromPoint(point) != window) continue;
            const auto color = GetPixel(desktop, point.x, point.y);
            if (color != CLR_INVALID &&
                std::abs(int(GetRValue(color)) - pixel[0]) < 10 &&
                std::abs(int(GetGValue(color)) - pixel[1]) < 10 &&
                std::abs(int(GetBValue(color)) - pixel[2]) < 10 &&
                SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y)) == HTCAPTION)
                ++matchingPixels;
        }
    }
    ReleaseDC(nullptr, desktop);
    if (matchingPixels < 8)
        throw std::runtime_error("Could not verify Ellen's visible pixels and drag region on the desktop");
    std::puts("DirectComposition: verified visible pixels, transparent hit-through and avatar drag region");
}

void checkAnimationTimer(const DesktopPlayback& playback)
{
    constexpr auto frames = 8;
    const auto firstFrame = playback.movingFrames + 1;
    const auto expected = firstFrame + frames;
    DesktopPlayback::Clock::time_point first;
    const auto deadline = DesktopPlayback::Clock::now() + std::chrono::seconds(3);
    while (!playback.failure && playback.movingFrames < expected && DesktopPlayback::Clock::now() < deadline) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 40, QS_ALLINPUT);
        MSG message;
        while (playback.movingFrames < expected && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) break;
            TranslateMessage(&message);
            DispatchMessageW(&message);
            if (first == DesktopPlayback::Clock::time_point{} && playback.movingFrames == firstFrame)
                first = playback.lastFrame;
        }
    }
    if (playback.failure) std::rethrow_exception(playback.failure);
    if (playback.movingFrames < expected) throw std::runtime_error("The desktop animation timer stopped");
    const auto elapsed = playback.lastFrame - first;
    if (elapsed < playback.frameInterval() * frames)
        throw std::runtime_error("Desktop animation exceeded its configured frame rate");
    std::printf("DirectComposition: animation timer presented %d frames at %.1f FPS (limit %d)\n",
        frames, frames / std::chrono::duration<double>(elapsed).count(), playback.settings.frameRateLimit);
}

void checkPickupBlend(Scene& scene)
{
    const auto headAt = [&](double time, const PickupMotion& pickup) {
        scene.animateStanding(time, pickup, {}, false);
        return scene.headTarget().value().center;
    };
    const auto gap = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
    };
    constexpr double lifted = .1, midpoint = .24, released = .5, regrabbed = .6;
    PickupMotion pickup;
    pickup.setHeld(lifted, true);
    const PickupMotion full{.clipStart = lifted, .transitionStart = lifted, .initialWeight = 1.f, .held = true};
    const auto midway = headAt(midpoint, pickup);
    if (gap(headAt(lifted, pickup), headAt(lifted, {})) > .001f ||
        gap(midway, headAt(midpoint, {})) < .02f || gap(midway, headAt(midpoint, full)) < .02f)
        throw std::runtime_error("Pickup did not blend from the standing pose");
    pickup.setHeld(released, false);
    if (gap(headAt(released, pickup), headAt(released, full)) > .001f ||
        gap(headAt(.8, pickup), headAt(.8, {})) > .001f)
        throw std::runtime_error("Release did not blend back to standing");
    const auto releasing = headAt(regrabbed, pickup);
    pickup.setHeld(regrabbed, true);
    if (gap(headAt(regrabbed, pickup), releasing) > .001f)
        throw std::runtime_error("Pickup interrupted the release pose");
}

void checkPoseScale(const DesktopPlayback& playback)
{
    const HeadTarget unit{{}, 1.f};
    for (std::size_t i = 0; i < playback.scenes.size(); i += 2) {
        const auto& standing = playback.scenes[i];
        const auto& seated = playback.scenes[i + 1];
        if (!standing || !seated) continue;
        const auto pixelsPerMetre = playback.renderer.projectHead(unit, standing->gpuIndex)[2];
        if (std::abs(playback.renderer.projectHead(unit, seated->gpuIndex)[2] - pixelsPerMetre) > .001f)
            throw std::runtime_error("Sitting and standing use different camera scales");
    }
    if (playback.unifiedScenes[0] && playback.unifiedScenes[1]) {
        const auto schoolScale = playback.renderer.projectHead(unit, playback.unifiedScenes[0]->gpuIndex)[2];
        const auto maidScale = playback.renderer.projectHead(unit, playback.unifiedScenes[1]->gpuIndex)[2];
        if (std::abs(schoolScale - maidScale) > .001f)
            throw std::runtime_error("School and maid unified scenes use different camera scales");
    }
}

void checkPickupRegionHandoff(DesktopPlayback& playback, double seconds)
{
    const auto prior = playback.mask;
    const auto area = playback.image;
    playback.move(playback.avatar, seconds);
    if (area != playback.image || prior.size() != playback.mask.size())
        throw std::runtime_error("The pickup test changed the render crop between frames");

    const auto region = CreateRectRgn(0, 0, 0, 0);
    if (!region) throw std::runtime_error("Could not create a region for the pickup test");
    const auto kind = GetWindowRgn(playback.avatar, region);
    const auto words = hitMaskWordsPerRow(area.width);
    unsigned protectedPixels = 0, clippedPixels = 0;
    for (std::size_t i = 0; i < prior.size(); ++i) {
        auto sharedFramePixels = prior[i] & ~playback.mask[i];
        while (sharedFramePixels) {
            const int x = int(i % words) * 32 + std::countr_zero(sharedFramePixels);
            const int y = int(i / words);
            const auto point = playback.canvasToClient(area.x + x, area.y + y);
            if (PtInRegion(region, point.x, point.y)) ++protectedPixels;
            else ++clippedPixels;
            sharedFramePixels &= sharedFramePixels - 1;
        }
    }
    DeleteObject(region);
    if (kind == ERROR || !protectedPixels || clippedPixels)
        throw std::runtime_error("The pickup window clipped pixels from the frame still being presented");
    std::printf("DirectComposition: protected %u outgoing pickup pixels during frame handoff\n", protectedPixels);
}

void checkStateSwitches(HWND window, DesktopPlayback& playback)
{
    const auto command = [&](UINT action) { SendMessageW(window, WM_COMMAND, action, 0); };
    const auto origin = [&] {
        POINT point{};
        ClientToScreen(window, &point);
        return POINT{point.x - playback.windowOffset.x, point.y - playback.windowOffset.y};
    };
    const auto before = origin();
    if (!playback.requestedSeated) command(toggleRest);
    const double tSitStart = playback.elapsed();
    playback.lastSeatSeconds = tSitStart;
    playback.move(window, tSitStart + Scene::seatTransitionDuration + 0.1);
    const auto after = origin();
    if (!playback.displayedSeated || before.x != after.x || before.y != after.y ||
        clientSize(window) != avatarClientSize)
        throw std::runtime_error("Sitting changed the fixed client or the projection origin");
    const auto seatedMask = playback.mask;

    if (!playback.standingAssets.empty()) {
        command(playStand);
        playback.seatTransition = 0.0;
        std::vector<std::uint8_t> previousMotion;
        for (std::size_t slot = 0; slot < playback.character.standingIdles.size(); ++slot) {
            const UINT action = playIdleBase + UINT(slot);
            command(MenuAction(action));
            if (!playback.manualIdle || playback.manualIdle->slot != slot)
                throw std::runtime_error("The manual motion menu did not select the requested clip");
            Sleep(35);
            playback.move(window, playback.elapsed());
            auto frame = playback.renderer.readPixels();
            if (playback.displayedSeated || playback.requestedSeated || frame.rgba == previousMotion)
                throw std::runtime_error("The manual action did not show the selected standing motion");
            previousMotion = std::move(frame.rgba);
        }
        command(playSeated);
        const double tManualSit = playback.elapsed();
        playback.lastSeatSeconds = tManualSit;
        playback.move(window, tManualSit + Scene::seatTransitionDuration + 0.1);
        if (!playback.displayedSeated || playback.manualIdle || !playback.manualRestLocked)
            throw std::runtime_error("Selecting seated from the action menu did not enter rest");
        command(stopMotion);
        if (playback.manualIdle || playback.manualRestLocked)
            throw std::runtime_error("Resuming auto-cycle did not clear manual action lock");
        command(playSeated);
        const double tReSit = playback.elapsed();
        playback.lastSeatSeconds = tReSit;
        playback.move(window, tReSit + Scene::seatTransitionDuration + 0.1);
        std::puts("Manual motions: verified all four clips, seated action, and auto-cycle resume");
    }

    RECT dragRect{};
    GetWindowRect(window, &dragRect);
    SendMessageW(window, WM_ENTERSIZEMOVE, 0, 0);
    playback.move(window, playback.pickup.clipStart + .75);
    if (playback.displayedSeated || !playback.requestedSeated ||
        (playback.maskCurrent && playback.mask == seatedMask))
        throw std::runtime_error("Picking up Ellen did not hide the seated scene");
    if (!playback.hitRegionSuspended)
        throw std::runtime_error("The pickup retained a window region during the native move loop");
    RECT expectedDragRect{};
    GetWindowRect(window, &expectedDragRect);
    OffsetRect(&dragRect, 32, 20);
    OffsetRect(&expectedDragRect, 32, 20);
    SendMessageW(window, WM_MOVING, 0, reinterpret_cast<LPARAM>(&dragRect));
    if (!EqualRect(&dragRect, &expectedDragRect))
        throw std::runtime_error("The native drag changed the fixed client or shifted the pickup origin");
    const auto draggedMask = playback.mask;
    const bool draggedMaskCurrent = playback.maskCurrent;
    checkDesktop(playback);

    SendMessageW(window, WM_EXITSIZEMOVE, 0, 0);
    playback.move(window, playback.resumeAt - restAfterDrag * .5);
    if (playback.displayedSeated || (draggedMaskCurrent && playback.mask == draggedMask))
        throw std::runtime_error("Dropping Ellen did not play standing idle before rest");
    checkPickupRegionHandoff(playback, playback.resumeAt - restAfterDrag * .4);
    playback.move(window, playback.resumeAt + .01);
    if (!playback.displayedSeated) throw std::runtime_error("Dropping Ellen did not resume rest");

    const auto outfit = playback.outfit;
    command(wearOutfitBase + UINT(playback.alternateOutfit()));
    playback.move(window, playback.resumeAt + .01);
    if (!playback.displayedSeated || playback.getScene(true).scene.outfit() == outfit)
        throw std::runtime_error("Switching outfits did not retain the seated state");
    checkDesktop(playback);

    command(toggleRest);
    const double tStandStart = playback.resumeAt + .02;
    playback.lastSeatSeconds = tStandStart;
    playback.move(window, tStandStart + Scene::seatTransitionDuration + 0.1);
    if (playback.displayedSeated || playback.getScene(false).scene.outfit() == outfit)
        throw std::runtime_error("Standing up did not retain the selected outfit");
    checkDesktop(playback);
    std::puts("DirectComposition: verified pickup, drop, rest, stand and outfit switching");
    checkPoseScale(playback);

    if (!playback.standingAssets.empty()) {
        for (std::size_t selected = 0; selected < playback.character.outfits.size(); ++selected) {
            auto& entry = playback.loadVrmScene(selected, false);
            if (!entry.scene.standingBounds()) continue;
            auto& scene = entry.scene;
            checkPickupBlend(scene);
            const float expectedMargin = playback.character.outfit(selected).springPickupMargin;
            scene.animateStanding(0);
            scene.animateStanding(.10, {.initialWeight = 1.f, .held = true});
            const auto pickup = scene.springSummary();
            if (pickup.groups == 0 || pickup.colliders == 0 || !pickup.contacts ||
                std::abs(pickup.skirtMargin - expectedMargin) > 1e-5f)
                throw std::runtime_error("The standing VRM pickup springs did not run");
            scene.animateStanding(.1666666667);
            const auto releasing = scene.springSummary().skirtMargin;
            if (releasing <= 0.f || releasing >= pickup.skirtMargin)
                throw std::runtime_error("The skirt margin did not ease after release");
            scene.animateStanding(.30);
            if (scene.springSummary().skirtMargin > 1e-6f)
                throw std::runtime_error("The pickup skirt margin did not return to zero");
        }
        std::puts("Standing rig: verified pickup, release, interrupted blends and skirt clearance");
    }
}

void checkLockedPixels(const DesktopPlayback& playback)
{
    const auto window = playback.avatar;
    const auto pixels = playback.renderer.readPixels();
    if (IsWindowVisible(window)) throw std::runtime_error("The interactive avatar is visible during mouse lock");
    check(DwmFlush(), "flush the click-through layer");
    POINT origin{};
    ClientToScreen(window, &origin);
    const auto desktop = GetDC(nullptr);
    if (!desktop) throw std::runtime_error("Could not sample the locked desktop");
    unsigned matches = 0;
    for (int y = 0; y < pixels.height && matches < 8; y += 12) {
        for (int x = 0; x < pixels.width && matches < 8; x += 12) {
            const auto* pixel = pixels.rgba.data() + (std::size_t(y) * pixels.width + x) * 4;
            if (pixel[3] != 255) continue;
            auto point = playback.canvasToClient(x, y);
            point.x += origin.x;
            point.y += origin.y;
            DWORD owner = 0;
            GetWindowThreadProcessId(WindowFromPoint(point), &owner);
            const auto color = GetPixel(desktop, point.x, point.y);
            if (owner != 0 && owner != GetCurrentProcessId() && color != CLR_INVALID &&
                std::abs(int(GetRValue(color)) - pixel[0]) < 10 &&
                std::abs(int(GetGValue(color)) - pixel[1]) < 10 &&
                std::abs(int(GetBValue(color)) - pixel[2]) < 10)
                ++matches;
        }
    }
    ReleaseDC(nullptr, desktop);
    if (matches < 8) throw std::runtime_error("Locked avatar pixels are missing or intercept input to other windows");
}

POINT avatarHitPoint(HWND window)
{
    RECT rect{};
    GetWindowRect(window, &rect);
    for (auto y = rect.top + 4; y < rect.bottom; y += 8)
        for (auto x = rect.left + 4; x < rect.right; x += 8)
            if (WindowFromPoint({x, y}) == window) return {x, y};
    throw std::runtime_error("Could not find the avatar's mouse hit region");
}

void checkPanelDrag(DesktopPlayback& playback)
{
    const auto window = playback.avatar;
    if (!IsWindowEnabled(window)) throw std::runtime_error("Opening a panel disabled the avatar");
    const auto point = avatarHitPoint(window);
    if (SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y)) != HTCAPTION)
        throw std::runtime_error("Opening a panel blocked dragging the avatar");
    RECT before{};
    GetWindowRect(window, &before);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    const int top = monitor.rcMonitor.top - 28;
    const POINT destination{point.x + 32, point.y + top - before.top};
    SendMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(point.x, point.y));
    if (GetCapture() != window) throw std::runtime_error("The avatar did not capture the pointer");
    auto local = destination;
    ScreenToClient(window, &local);
    SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(local.x, local.y));
    const bool pickedUp = playback.movingAvatar && playback.pickup.held;
    local = destination;
    ScreenToClient(window, &local);
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(local.x, local.y));
    RECT after{}, expected = before;
    OffsetRect(&expected, 32, top - before.top);
    GetWindowRect(window, &after);
    if (!pickedUp || playback.movingAvatar || playback.pickup.held || GetCapture() == window)
        throw std::runtime_error("The avatar did not pick up and drop while a panel was open");
    if (!EqualRect(&after, &expected)) throw std::runtime_error("Dropping the avatar moved it away from the pointer destination");
    SetWindowPos(window, nullptr, before.left, before.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void checkPanelFollow(DesktopPlayback& playback)
{
    const auto panel = playback.settingsUi.handle();
    RECT avatar{}, before{};
    GetWindowRect(playback.avatar, &avatar);
    GetWindowRect(panel, &before);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(playback.avatar, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto offset = before.left - monitor.rcWork.left > monitor.rcWork.right - before.right ? -80 : 80;
    const auto moveAvatar = [&](int dx) {
        SetWindowPos(playback.avatar, nullptr, avatar.left + dx, avatar.top, 0, 0,
            SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        playback.drawSettings();
    };
    moveAvatar(offset);
    RECT start{};
    GetWindowRect(panel, &start);
    const auto goal = playback.settingsUi.destination();
    if (!goal || EqualRect(&*goal, &before) || !EqualRect(&start, &before))
        throw std::runtime_error("The settings panel did not schedule a follow animation");
    Sleep(180);
    playback.drawSettings();
    RECT arrived{};
    GetWindowRect(panel, &arrived);
    if (!EqualRect(&arrived, &*goal))
        throw std::runtime_error("The settings panel did not reach its follow destination");
    moveAvatar(0);
    std::puts("Desktop controls: verified the settings panel's animated follow destination");
}

void checkMenus(DesktopPlayback& playback)
{
    constexpr UINT_PTR popupProbe = 20;
    constexpr int changedFrameRate = 20;
    bool menuAbovePet = false;
    SetPropW(playback.controls, L"EllenMenuProbe", &menuAbovePet);
    if (!SetTimer(playback.controls, popupProbe, 200, [](HWND owner, UINT, UINT_PTR id, DWORD) {
            KillTimer(owner, id);
            const auto* state = reinterpret_cast<DesktopPlayback*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
            const auto result = static_cast<bool*>(GetPropW(owner, L"EllenMenuProbe"));
            const auto isAbove = [](HWND popup, HWND window) {
                for (auto below = GetWindow(popup, GW_HWNDNEXT); below; below = GetWindow(below, GW_HWNDNEXT)) {
                    if (below == window) return true;
                }
                return false;
            };
            for (HWND popup = nullptr; (popup = FindWindowExW(nullptr, popup, L"#32768", nullptr));) {
                if (GetWindowThreadProcessId(popup, nullptr) == GetCurrentThreadId() && IsWindowVisible(popup)) {
                    *result = isAbove(popup, state->avatar) && isAbove(popup, state->agent.controlsWindow());
                    break;
                }
            }
            if (state->menuOpen) EndMenu();
        })) throw std::runtime_error("Could not set the right-click menu stacking probe");
    const auto point = avatarHitPoint(playback.avatar);
    SendMessageW(playback.avatar, WM_NCRBUTTONUP, HTCAPTION, MAKELPARAM(point.x, point.y));
    const bool timerStillArmed = KillTimer(playback.controls, popupProbe) != FALSE;
    RemovePropW(playback.controls, L"EllenMenuProbe");
    if (timerStillArmed || !menuAbovePet)
        throw std::runtime_error("The right-click menu was not above the animated avatar and its controls");
    std::puts("Desktop controls: verified right-click menu above the animated avatar and dock");

    if (!SetTimer(playback.controls, popupProbe, 50, [](HWND owner, UINT, UINT_PTR id, DWORD) {
            KillTimer(owner, id);
            const auto* state = reinterpret_cast<DesktopPlayback*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
            if (state->menuOpen) EndMenu();
        })) throw std::runtime_error("Could not set the native menu probe");
    const auto binding = playback.settings.menu;
    SendMessageW(playback.controls, WM_HOTKEY, menuHotkeyId, MAKELPARAM(binding.modifiers, binding.key));
    // The callback clears the probe timer only after dispatch enters the popup's modal loop.
    if (KillTimer(playback.controls, popupProbe))
        throw std::runtime_error("The global hotkey did not open the native pet menu");

    SendMessageW(playback.avatar, WM_COMMAND, openSettings, 0);
    if (!playback.settingsUi.visible()) throw std::runtime_error("Could not open the ImGui settings window");
    playback.drawSettings();
    checkPanelDrag(playback);
    if (!playback.settingsUi.visible()) throw std::runtime_error("Moving the avatar closed the settings window");
    std::puts("Desktop controls: verified dragging with settings open");
    checkPanelFollow(playback);
    const auto draftScale = playback.settings.avatarScale >= 1.f ? .9f : 1.f;
    playback.settingsDraft.avatarScale = draftScale;
    playback.settingsDraft.menu = {VK_F9, MOD_CONTROL | MOD_SHIFT};
    playback.settingsDraft.voice = {'B', MOD_ALT};
    playback.settingsDraft.frameRateLimit = changedFrameRate;
    playback.settingsDraft.workspacePersonaMode = "full";
    playback.settingsDraft.fastVoiceCommands = false;
    playback.applySettings();
    if (!playback.settingsDialog || playback.hasSettingsDiff())
        throw std::runtime_error("applySettings should keep the settings dialog open and clear the diff");
    playback.closeSettings();
    playback.move(playback.avatar, playback.elapsed());
    if (!playback.hotkeyRegistered || !playback.voiceHotkeyRegistered ||
        playback.settings.avatarScale != draftScale ||
        playback.projectionSize != playback.projectionForScale(draftScale) ||
        clientSize(playback.avatar) != avatarClientSize ||
        playback.settings.menu != Hotkey{VK_F9, MOD_CONTROL | MOD_SHIFT} || playback.settings.voice != Hotkey{'B', MOD_ALT} ||
        playback.settings.frameRateLimit != changedFrameRate ||
        playback.settings.workspacePersonaMode != "full" ||
        playback.settings.fastVoiceCommands != false)
        throw std::runtime_error("The settings dialog did not apply the scale, hotkeys, agent settings, and frame rate");
    std::puts("Desktop controls: verified the global menu, avatar scale, hotkey rebinding, agent settings, and frame rate setting");
}

void checkControls(HWND window, DesktopPlayback& playback)
{
    if (!playback.trayReady) throw std::runtime_error("The Windows notification area did not accept the tray icon");
    const auto command = [&](UINT action) { SendMessageW(window, WM_COMMAND, action, 0); };
    playback.move(window, playback.elapsed());
    const auto dock = playback.agent.controlsWindow();
    if (!dock || !IsWindowVisible(dock))
        throw std::runtime_error("Could not show the desktop Agent controls");
    const auto compact = clientSize(dock);
    const auto clickDockX = [&](float frac) {
        const POINT local{int(std::lround(compact.width * frac)), compact.height / 2};
        auto screen = local;
        ClientToScreen(dock, &screen);
        POINT previous{};
        GetCursorPos(&previous);
        SetCursorPos(screen.x, screen.y);
        const auto position = MAKELPARAM(local.x, local.y);
        SendMessageW(dock, WM_MOUSEMOVE, 0, position);
        playback.agent.tick();
        SendMessageW(dock, WM_LBUTTONDOWN, MK_LBUTTON, position);
        playback.agent.tick();
        SendMessageW(dock, WM_LBUTTONUP, 0, position);
        playback.move(window, playback.elapsed());
        playback.agent.tick();
        SetCursorPos(previous.x, previous.y);
    };
    // Slot 3 (Edit/Input) expands the bottom single-line input bar
    clickDockX(0.507f);
    if (clientSize(dock).height <= compact.height || playback.settingsDialog)
        throw std::runtime_error("The Input toggle did not expand the single-line text bar");
    SendMessageW(dock, WM_KEYDOWN, VK_ESCAPE, 0);
    playback.move(window, playback.elapsed());
    playback.agent.tick();
    SendMessageW(dock, WM_KEYUP, VK_ESCAPE, 0);
    playback.move(window, playback.elapsed());
    if (clientSize(dock) != compact) throw std::runtime_error("Pressing Esc did not collapse the input bar");
    // Slot 6 (Gear) toggles Settings/Activity
    clickDockX(0.92f);
    if (!playback.settingsDialog) throw std::runtime_error("Could not open Settings/Activity from the Gear button");
    clickDockX(0.92f);
    if (playback.settingsDialog) throw std::runtime_error("Could not close Settings/Activity from the Gear button");
    std::puts("Desktop controls: verified unified 7-slot pill dock (Input toggle + Gear Settings)");
    const bool originalTopmost = playback.settings.topmost;
    command(toggleTopmost);
    if (bool(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) == originalTopmost)
        throw std::runtime_error("The topmost switch did not change the window order");
    command(toggleTopmost);

    playback.move(window, 0);
    const auto unframedSize = clientSize(window);
    const auto unframedImage = playback.renderer.readPixels();
    POINT unframedOrigin{}, framedOrigin{};
    ClientToScreen(window, &unframedOrigin);
    playback.move(window, 0, true);
    command(toggleFrame);
    playback.move(window, 0);
    ClientToScreen(window, &framedOrigin);
    const auto framedImage = playback.renderer.readPixels();
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    if ((style & WS_CAPTION) != WS_CAPTION || (style & WS_MAXIMIZEBOX) ||
        clientSize(window) != unframedSize ||
        framedOrigin.x != unframedOrigin.x || framedOrigin.y != unframedOrigin.y ||
        framedImage.width != unframedImage.width || framedImage.height != unframedImage.height ||
        framedImage.rgba != unframedImage.rgba)
        throw std::runtime_error("The captioned window changed the fixed client or the rendered avatar");
    check(DwmFlush(), "flush the framed window");
    const auto desktop = GetDC(nullptr);
    if (!desktop) throw std::runtime_error("Could not sample the framed window");
    const auto corner = GetPixel(desktop, framedOrigin.x + 1, framedOrigin.y + 1);
    ReleaseDC(nullptr, desktop);
    if (corner == CLR_INVALID || std::abs(int(GetRValue(corner)) - 23) > 2 ||
        std::abs(int(GetGValue(corner)) - 26) > 2 || std::abs(int(GetBValue(corner)) - 33) > 2)
        throw std::runtime_error("The framed window did not fill its background");
    command(toggleFrame);
    checkDesktop(playback);

    const auto wheel = [&](int delta, POINT point) {
        RECT before{}, after{};
        GetWindowRect(window, &before);
        SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, delta), MAKELPARAM(point.x, point.y));
        if (playback.failure) std::rethrow_exception(playback.failure);
        GetWindowRect(window, &after);
        if (!EqualRect(&before, &after)) throw std::runtime_error("Wheel zoom changed the desktop window rectangle");
    };
    const auto originalScale = playback.settings.avatarScale;
    const int delta = originalScale > .6f ? -WHEEL_DELTA : WHEEL_DELTA;
    const auto targetScale = originalScale + (delta > 0 ? .1f : -.1f);
    wheel(delta, avatarHitPoint(window));
    if (playback.projectionSize != playback.projectionForScale(targetScale) ||
        clientSize(window) != avatarClientSize ||
        std::abs(loadDesktopSettings(playback.character, playback.profile).avatarScale - targetScale) > .001f)
        throw std::runtime_error("Wheel zoom did not resize the avatar and save its scale");
    playback.move(window, playback.elapsed());
    checkPoseScale(playback);
    auto wheelPoint = avatarHitPoint(window);
    wheel(-delta, wheelPoint);
    if (std::abs(playback.settings.avatarScale - originalScale) > .001f)
        throw std::runtime_error("Reversing wheel zoom did not restore the avatar's size");
    playback.move(window, playback.elapsed());
    wheelPoint = avatarHitPoint(window);

    const auto foreground = GetForegroundWindow();
    const bool petFocused = foreground && GetAncestor(foreground, GA_ROOTOWNER) == window;
    playback.select(toggleClickThrough, true);
    if (!playback.settings.clickThrough || playback.hotkeyRegistered ||
        playback.voiceHotkeyRegistered != !playback.settings.voice.empty() ||
        IsWindowVisible(dock) || (!petFocused && GetForegroundWindow() != foreground))
        throw std::runtime_error("Mouse lock did not suppress activation and global menu input");
    if (!loadDesktopSettings(playback.character, playback.profile).clickThrough)
        throw std::runtime_error("Mouse lock was not persisted");
    checkLockedPixels(playback);
    wheel(delta, wheelPoint);
    command(toggleClickThrough);
    command(wearOutfitBase + UINT(playback.alternateOutfit()));
    if (!playback.settings.clickThrough || IsWindowVisible(window) ||
        std::abs(playback.settings.avatarScale - originalScale) > .001f)
        throw std::runtime_error("An avatar command bypassed mouse lock");
    checkAnimationTimer(playback);
    playback.select(toggleClickThrough, true);
    if (playback.settings.clickThrough || !IsWindowVisible(window) || !IsWindowVisible(dock))
        throw std::runtime_error("The tray could not restore interaction");
    checkDesktop(playback);
    const auto checkWheelLimit = [&](int step, float scale) {
        wheel(20 * step, avatarHitPoint(window));
        wheel(step, avatarHitPoint(window));
        if (playback.settings.avatarScale != scale || playback.projectionSize != playback.projectionForScale(scale) ||
            clientSize(window) != avatarClientSize || loadDesktopSettings(playback.character, playback.profile).avatarScale != scale)
            throw std::runtime_error("Wheel zoom did not stop at the configured scale limit");
        std::printf("Desktop controls: %s wheel limit %d%%, native client %dx%d\n",
            playback.framed ? "framed" : "transparent", int(std::lround(scale * 100)),
            avatarClientSize.width, avatarClientSize.height);
    };
    checkWheelLimit(-WHEEL_DELTA, DesktopSettings::minAvatarScale);
    checkWheelLimit(WHEEL_DELTA, DesktopSettings::maxAvatarScale);
    command(toggleFrame);
    checkWheelLimit(-WHEEL_DELTA, DesktopSettings::minAvatarScale);
    checkWheelLimit(WHEEL_DELTA, DesktopSettings::maxAvatarScale);
    command(toggleFrame);
    std::puts("Desktop controls: verified wheel zoom, consistent pose scale, persistence and click-through behavior");
    std::puts("Desktop controls: verified tray registration, topmost, fixed client with identical avatar pixels, and tray restore");
    checkMenus(playback);
    checkAnimationTimer(playback);
    const auto persisted = loadDesktopSettings(playback.character, playback.profile);
    if (persisted.avatarScale != playback.settings.avatarScale ||
        persisted.menu != playback.settings.menu ||
        persisted.voice != playback.settings.voice || persisted.topmost != originalTopmost || persisted.clickThrough ||
        persisted.outfit != playback.settings.outfit || persisted.frameRateLimit != playback.settings.frameRateLimit ||
        persisted.workspacePersonaMode != playback.settings.workspacePersonaMode ||
        persisted.fastVoiceCommands != playback.settings.fastVoiceCommands)
        throw std::runtime_error("Desktop settings did not survive loading the native profile again");
    std::puts("Desktop controls: verified window, shortcut, and frame rate settings round trip");
}

void checkEventVoices(DesktopPlayback& playback, const std::filesystem::path& library)
{
    auto& speech = playback.speech.emplace(ProfilePaths{playback.profile.native}, library);
    const auto mapping = playback.profile.native / "Voices/mapping.json";
    std::filesystem::create_directory(mapping.parent_path());
    const auto replaceMapping = [&](std::string_view json) {
        std::ofstream file(mapping);
        file << json;
        file.close();
        if (!file) throw std::runtime_error("Could not write the voice test bindings");
    };
    replaceMapping(R"({
        "idleCooldownSeconds":120,
        "triggers":[
            {"trigger":"head","cooldownSeconds":8,"voices":["sleepy","your_choice"]},
            {"trigger":"drag","voices":["surprised"]},
            {"trigger":"place","voices":["your_choice"]},
            {"trigger":"idle.relaxed","voices":["surprised"]},
            {"trigger":"idle.thinking","voices":["your_choice"]}
        ]
    })");
    const auto waitUntilQuiet = [&] {
        const auto deadline = DesktopPlayback::Clock::now() + std::chrono::seconds(3);
        while (speech.update(playback.elapsed()).speaking && DesktopPlayback::Clock::now() < deadline) Sleep(15);
        if (speech.update(playback.elapsed()).speaking)
            throw std::runtime_error("The Windows audio output did not finish the WAV");
    };

    playback.move(playback.avatar, 0);
    const auto& active = playback.getScene(playback.displayedSeated);
    const auto head = active.scene.headTarget();
    if (!head) throw std::runtime_error("The displayed rig has no head interaction anchor");
    const auto projected = playback.renderer.projectHead(*head, active.gpuIndex);
    const auto canvas = playback.canvasSize();
    if (projected[0] <= 0 || projected[0] >= canvas.width || projected[1] <= 0 ||
        projected[1] >= canvas.height || projected[2] < 10)
        throw std::runtime_error("The projected head interaction anchor is outside the viewport");
    const auto silent = playback.renderer.readPixels();
    bool gesture = false;
    for (int i = 0; i < 16 && !gesture; ++i) {
        const float angle = i * std::numbers::pi_v<float> / 4.f;
        const float radius = std::min(projected[2], 20.f);
        gesture = playback.headPat.sample(HeadPat::Point{std::cos(angle) * radius, std::sin(angle) * radius},
            projected[2] + .01f, i * .03);
    }
    if (!gesture || !speech.react(VoiceTrigger::head, playback.elapsed()))
        throw std::runtime_error("The head gesture did not start a real voice WAV");
    if (speech.react(VoiceTrigger::place, playback.elapsed()))
        throw std::runtime_error("An event interrupted speech in progress");
    bool animated = false;
    const auto deadline = DesktopPlayback::Clock::now() + std::chrono::seconds(2);
    while (DesktopPlayback::Clock::now() < deadline) {
        const auto frame = speech.update(playback.elapsed());
        if (!frame.speaking) break;
        if (std::any_of(frame.mouth.begin(), frame.mouth.end(), [](float value) { return value > .08f; })) {
            playback.move(playback.avatar, 0);
            if (playback.renderer.readPixels().rgba != silent.rgba) {
                animated = true;
                break;
            }
        }
        Sleep(15);
    }
    if (!animated) throw std::runtime_error("The audio cursor did not animate the rendered mouth");
    waitUntilQuiet();
    playback.move(playback.avatar, 0);
    if (playback.renderer.readPixels().rgba != silent.rgba || speech.react(VoiceTrigger::head, playback.elapsed()))
        throw std::runtime_error("The mouth did not close or the head reaction ignored its cooldown");

    SendMessageW(playback.avatar, WM_ENTERSIZEMOVE, 0, 0);
    if (speech.update(playback.elapsed()).speaking)
        throw std::runtime_error("Entering the move loop without moving the avatar played a pickup reaction");
    SendMessageW(playback.avatar, WM_MOVING, 0, 0);
    if (!speech.update(playback.elapsed()).speaking)
        throw std::runtime_error("Pickup did not start a voice");
    waitUntilQuiet();
    SendMessageW(playback.avatar, WM_EXITSIZEMOVE, 0, 0);
    if (!speech.update(playback.elapsed()).speaking)
        throw std::runtime_error("Drop did not start a voice");
    SendMessageW(playback.avatar, WM_COMMAND, wearOutfitBase + UINT(playback.alternateOutfit()), 0);
    if (speech.update(playback.elapsed()).speaking)
        throw std::runtime_error("The old outfit kept speaking after being replaced");

    const double base = playback.elapsed();
    if (!speech.react(VoiceTrigger::head, base + 10))
        throw std::runtime_error("Head reaction did not recover after the cooldown");
    waitUntilQuiet();
    speech.observeIdle(0, base + 30);
    if (speech.update(base + 30).speaking) throw std::runtime_error("The first idle triggered speech");
    speech.observeIdle(1, base + 31);
    if (!speech.update(base + 31).speaking) throw std::runtime_error("Idle change did not trigger speech");
    waitUntilQuiet();
    speech.observeIdle(2, base + 32);
    if (speech.update(base + 32).speaking) throw std::runtime_error("The shared idle cooldown was ignored");
    speech.observeIdle(1, base + 152);
    if (!speech.update(base + 152).speaking) throw std::runtime_error("Idle speech did not recover after the shared cooldown");
    speech.outfitChanged();
    replaceMapping("{");
    if (!speech.react(VoiceTrigger::place, base + 153))
        throw std::runtime_error("An invalid binding edit discarded the last valid settings");
    speech.outfitChanged();
    replaceMapping(R"({"enabled":false,"triggers":[]})");
    if (speech.react(VoiceTrigger::head, base + 154))
        throw std::runtime_error("Disabling event voices in the settings did not take effect");
    std::puts("Ellen voice: verified output, mouth animation, head pat, pickup/drop, cooldowns, outfit change, and reload");
}

unsigned verifyTransparentAlphaAndRegion(HWND window, const DesktopPlayback& playback, const char* label)
{
    const auto pixels = playback.renderer.readPixels();
    if (pixels.width < 320 || pixels.height < 320)
        throw std::runtime_error(std::string(label) + ": render target is unexpectedly small");
    const auto alphaAt = [&](int x, int y) {
        return pixels.rgba[(std::size_t(y) * pixels.width + x) * 4 + 3];
    };
    if (alphaAt(0, 0) != 0 || alphaAt(pixels.width - 1, 0) != 0 ||
        alphaAt(0, pixels.height - 1) != 0 || alphaAt(pixels.width - 1, pixels.height - 1) != 0)
        throw std::runtime_error(std::string(label) + ": transparent corners should have zero alpha");

    const auto region = CreateRectRgn(0, 0, 0, 0);
    if (!region) throw std::runtime_error("Could not allocate hit region for transparent verification");
    const auto kind = GetWindowRgn(window, region);

    unsigned transparent = 0, partial = 0, opaque = 0, regionErrors = 0;
    for (int y = 0; y < pixels.height; ++y) {
        for (int x = 0; x < pixels.width; ++x) {
            const auto alpha = alphaAt(x, y);
            if (alpha == 0) ++transparent;
            else if (alpha == 255) ++opaque;
            else ++partial;
            const auto pt = playback.canvasToClient(x, y);
            const bool inRgn = PtInRegion(region, pt.x, pt.y) != FALSE;
            if (inRgn != (alpha != 0)) ++regionErrors;
        }
    }
    DeleteObject(region);
    if (kind == ERROR || transparent < 1000 || opaque < 1000 || partial < 50 || regionErrors > 0)
        throw std::runtime_error(std::string(label) + ": failed transparent alpha or hit-region verification");
    return opaque;
}

void checkUnifiedSeat(HWND window, DesktopPlayback& playback)
{
    const auto outfitBefore = playback.outfit;
    const bool perspBefore = playback.settings.avatarPerspective;
    for (std::size_t testedOutfit = 0; testedOutfit < playback.character.outfits.size(); ++testedOutfit) {
        SendMessageW(window, WM_COMMAND, wearOutfitBase + UINT(testedOutfit), 0);
        if (playback.outfit != testedOutfit)
            throw std::runtime_error("Could not switch outfit for unified stand/sit test");

        // Ensure we start in perspective mode at standing endpoint (t = 0, chair hidden)
        if (!playback.settings.avatarPerspective)
            SendMessageW(window, WM_COMMAND, togglePerspective, 0);
        playback.manualIdle.reset();
        playback.manualRestLocked = false;
        playback.autoIdleOffset = 0.0;
        playback.requestedSeated = false;
        playback.seatTransition = 0.0;
        playback.lastSeatSeconds = 0.0;
        playback.move(window, 0.0);
        if (playback.displayedSeated || playback.getUnifiedScene().scene.showSeatedProps() ||
            clientSize(window) != avatarClientSize)
            throw std::runtime_error("Initial transparent standing state is invalid");
        const auto transparentStand = playback.renderer.readPixels();
        const unsigned standOpaque = verifyTransparentAlphaAndRegion(window, playback, "standing");
        const auto camStanding = playback.getUnifiedScene().scene.unifiedCamera().value().position;

        if (!playback.standingAssets.empty()) {
            // Verify standing idle auto-cycles motions and automatically enters seated rest on slot 4 (120-150s).
            playback.move(window, 35.0);
            const auto standAt35 = playback.renderer.readPixels();
            if (standAt35.rgba == transparentStand.rgba)
                throw std::runtime_error("Standing idle did not animate or cycle across standing motions");
            playback.lastSeatSeconds = 120.0;
            playback.move(window, 121.0);
            if (!playback.requestedSeated || playback.seatTransition <= 0.5)
                throw std::runtime_error("Auto-idle rotation did not automatically sit down in slot 4");
            playback.lastSeatSeconds = 150.0;
            playback.move(window, 151.0);
            if (playback.requestedSeated)
                throw std::runtime_error("Auto-idle rotation did not automatically stand back up after slot 4");
            playback.requestedSeated = false;
            playback.seatTransition = 0.0;
            playback.lastSeatSeconds = 0.0;
            playback.move(window, 0.0);
        }

        // Start sit transition (forward along frames 1..110): chair appears immediately as transition begins
        SendMessageW(window, WM_KEYDOWN, VK_SPACE, 0);
        if (!playback.requestedSeated)
            throw std::runtime_error("Spacebar did not start unified sit transition");
        playback.move(window, 0.05);
        const unsigned earlySitOpaque = verifyTransparentAlphaAndRegion(window, playback, "early-sit");
        if (earlySitOpaque <= standOpaque + 2000)
            throw std::runtime_error("Chair did not appear when leaving standing pose into sit transition");

        for (int step = 1; step <= 6; ++step) playback.move(window, step * 0.20);
        const double midPhase = playback.seatTransition;
        const auto headMid = playback.getUnifiedScene().scene.headTarget().value().center;
        const auto camMid = playback.getUnifiedScene().scene.unifiedCamera().value().position;
        const auto transparentMid = playback.renderer.readPixels();
        if (midPhase < 1.3 || midPhase > Scene::seatTransitionDuration - 0.15 || transparentMid.rgba == transparentStand.rgba)
            throw std::runtime_error("Unified stand-to-sit transition did not advance smoothly");
        verifyTransparentAlphaAndRegion(window, playback, "mid-transition");

        // Reverse mid-transition and verify zero teleport at reversal frame and smooth backward motion
        SendMessageW(window, WM_KEYDOWN, VK_SPACE, 0);
        if (playback.requestedSeated)
            throw std::runtime_error("Spacebar did not reverse unified transition");
        const auto headAfterReverse = playback.getUnifiedScene().scene.headTarget().value().center;
        const float reverseJump = std::hypot(headAfterReverse[0] - headMid[0],
            headAfterReverse[1] - headMid[1], headAfterReverse[2] - headMid[2]);
        if (reverseJump > 1e-4f)
            throw std::runtime_error("Reversing mid-transition teleported the character");
        playback.move(window, 1.40);
        if (playback.seatTransition >= midPhase)
            throw std::runtime_error("Reversed unified transition did not move backward toward standing");

        // Resume forward transition to seated endpoint (frame 110): chair + lollipop shown, transparent background
        SendMessageW(window, WM_COMMAND, toggleRest, 0);
        for (int step = 1; step <= 16; ++step) playback.move(window, 1.40 + step * 0.20);
        if (std::abs(playback.seatTransition - Scene::seatTransitionDuration) > 1e-4 ||
            !playback.displayedSeated || !playback.getUnifiedScene().scene.showSeatedProps())
            throw std::runtime_error("Unified transition did not pause at the seated endpoint with seated props visible");
        verifyTransparentAlphaAndRegion(window, playback, "seated-perspective");
        const auto seatedPerspImage = playback.renderer.readPixels();
        const auto camSeated = playback.getUnifiedScene().scene.unifiedCamera().value().position;
        if (std::hypot(camSeated[0] - camStanding[0], camSeated[1] - camStanding[1], camSeated[2] - camStanding[2]) < 2.0f ||
            std::hypot(camMid[0] - camStanding[0], camMid[1] - camStanding[1], camMid[2] - camStanding[2]) < 0.5f)
            throw std::runtime_error("Unified camera did not orbit smoothly between standing and seated poses");

        // Verify seated idle motion continues while paused at seated endpoint
        playback.move(window, 5.40);
        const auto seatedIdleImage = playback.renderer.readPixels();
        if (seatedIdleImage.rgba == seatedPerspImage.rgba)
            throw std::runtime_error("Seated idle motion stopped while paused at the seated endpoint");

        // Verify Ortho <-> Perspective toggle at seated pose
        SendMessageW(window, WM_COMMAND, togglePerspective, 0);
        if (playback.settings.avatarPerspective)
            throw std::runtime_error("Could not switch to orthographic camera");
        verifyTransparentAlphaAndRegion(window, playback, "seated-ortho");
        const auto seatedOrthoImage = playback.renderer.readPixels();
        if (seatedOrthoImage.rgba == seatedIdleImage.rgba)
            throw std::runtime_error("Switching to orthographic camera did not update the rendered projection");
        SendMessageW(window, WM_COMMAND, togglePerspective, 0);
        if (!playback.settings.avatarPerspective)
            throw std::runtime_error("Could not restore perspective camera");

        // Transition back to standing (110 -> 1) and confirm chair hides cleanly again
        SendMessageW(window, WM_COMMAND, toggleRest, 0);
        for (int step = 1; step <= 20; ++step) playback.move(window, 5.40 + step * 0.20);
        if (playback.seatTransition > 1e-4 || playback.displayedSeated ||
            playback.getUnifiedScene().scene.showSeatedProps())
            throw std::runtime_error("Unified transition did not return smoothly to standing");
        const unsigned stoodBackUpOpaque = verifyTransparentAlphaAndRegion(window, playback, "stood-back-up");
        if (stoodBackUpOpaque >= earlySitOpaque - 1000)
            throw std::runtime_error("Chair did not hide cleanly after standing back up");

        std::printf("Unified transparent stand/sit/chair verified for %s outfit (stand=%u px, chair-on=%u px, stood-up=%u px)\n",
            std::string(playback.character.outfit(testedOutfit).id).c_str(),
            standOpaque, earlySitOpaque, stoodBackUpOpaque);
    }

    SendMessageW(window, WM_COMMAND, wearOutfitBase + UINT(outfitBefore), 0);
    if (playback.settings.avatarPerspective != perspBefore)
        SendMessageW(window, WM_COMMAND, togglePerspective, 0);
    playback.settings.frameRateLimit = 60;
    playback.requestedSeated = false;
    playback.seatTransition = 0.0;
    playback.lastSeatSeconds = 0.0;
    playback.move(window, 0.0);
    checkAnimatedHitRegion(window, playback);
    checkPoseScale(playback);
    checkAnimationTimer(playback);
    std::puts("Unified transparent stand/sit smoke: verified both outfits, chair hide/show, lollipop, mid-transition reversal, ortho/perspective, and hit region");
}

namespace {
struct HttpResult {
    int status = 0;
    Json body;
};

HttpResult localHttp(std::uint16_t port, std::string_view method, std::string_view path,
    std::string_view token = {}, const std::string& body = {})
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) throw std::runtime_error("Failed to create smoke test HTTP socket");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        throw std::runtime_error("Failed to connect to LocalServer on 127.0.0.1");
    }
    std::ostringstream req;
    req << method << ' ' << path << " HTTP/1.1\r\n"
        << "Host: 127.0.0.1:" << port << "\r\n";
    if (!token.empty()) req << "Authorization: Bearer " << token << "\r\n";
    if (!body.empty()) {
        req << "Content-Type: application/json; charset=utf-8\r\n"
            << "Content-Length: " << body.size() << "\r\n";
    }
    req << "Connection: close\r\n\r\n" << body;
    const std::string rawReq = req.str();
    send(s, rawReq.data(), int(rawReq.size()), 0);

    std::string resp;
    char buf[4096];
    int n = 0;
    while ((n = recv(s, buf, sizeof(buf), 0)) > 0) resp.append(buf, std::size_t(n));
    closesocket(s);

    const auto hdrEnd = resp.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) throw std::runtime_error("Malformed HTTP response from LocalServer");
    const auto sp1 = resp.find(' ');
    const int status = std::stoi(resp.substr(sp1 + 1, 3));
    const auto parsed = Json::parse(resp.substr(hdrEnd + 4), nullptr, false);
    return {status, parsed};
}
} // namespace

void checkAgent(HWND window, DesktopPlayback& playback)
{
    if (!playback.localServer.running())
        throw std::runtime_error("LocalServer failed to start on loopback");
    const auto port = playback.localServer.port();
    const auto& token = playback.localServer.token();

    // 1. Health check (unauthenticated)
    const auto health = localHttp(port, "GET", "/v1/health");
    if (health.status != 200 || !health.body.value("ok", false) ||
        health.body.value("pid", std::uint32_t{0}) != std::uint32_t(GetCurrentProcessId()))
        throw std::runtime_error("LocalServer /v1/health check failed");

    // 2. Auth enforcement + 413 payload limit
    const auto unauth = localHttp(port, "POST", "/v1/control", "", R"({"pose":"seated"})");
    if (unauth.status != 401)
        throw std::runtime_error("LocalServer did not reject unauthenticated /v1/control");
    {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            const std::string bigHdr = "POST /v1/control HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " +
                token + "\r\nContent-Length: 2097152\r\nConnection: close\r\n\r\n";
            send(s, bigHdr.data(), int(bigHdr.size()), 0);
            char buf[512]{};
            const int n = recv(s, buf, sizeof(buf) - 1, 0);
            closesocket(s);
            if (n <= 0 || std::string_view(buf, std::size_t(n)).find("413") == std::string_view::npos)
                throw std::runtime_error("LocalServer did not return 413 for >1MB Content-Length");
        } else {
            closesocket(s);
            throw std::runtime_error("Failed to connect for 413 check");
        }
    }

    // 3. v1 memory migration + GET / POST / DELETE /v1/memory
    {
        const auto memPath = playback.profile.native / "chat" / "memory.json";
        std::filesystem::create_directories(memPath.parent_path());
        std::ofstream out(memPath, std::ios::binary | std::ios::trunc);
        out << R"({"items":["饮品偏好：无糖冰美式","不要太吵"]})";
    }
    const auto memV1 = localHttp(port, "GET", "/v1/memory", token);
    if (memV1.status != 200 || memV1.body.value("version", 0) != 2 ||
        !memV1.body["items"].is_array() || memV1.body["items"].size() != 2)
        throw std::runtime_error("LocalServer did not auto-migrate v1 memory.json to v2");

    const auto memSave = localHttp(port, "POST", "/v1/memory", token,
        R"({"key":"称呼","value":"绳匠","category":"profile","source":"smoke"})");
    if (memSave.status != 200 || !memSave.body.value("ok", false))
        throw std::runtime_error("LocalServer POST /v1/memory failed");

    const auto memAfterSave = playback.localServer.listMemory();
    if (memAfterSave.size() != 3)
        throw std::runtime_error("LocalServer C++ listMemory did not match HTTP POST");

    const auto memDel = localHttp(port, "DELETE", "/v1/memory", token, R"({"key":"称呼"})");
    if (memDel.status != 200 || !memDel.body.value("removed", false) ||
        playback.localServer.listMemory().size() != 2)
        throw std::runtime_error("LocalServer DELETE /v1/memory failed");

    // 4. POST /v1/control -> pose + outfit + bubble
    const auto ctrl = localHttp(port, "POST", "/v1/control", token,
        R"({"pose":"seated","outfit":"maid","bubble":"测试气泡已收到"})");
    if (ctrl.status != 200) throw std::runtime_error("LocalServer POST /v1/control failed");
    playback.move(window, playback.elapsed());
    if (!playback.requestedSeated || playback.character.outfit(playback.outfit).id != "maid" ||
        playback.agent.bubbleText().empty())
        throw std::runtime_error("LocalServer /v1/control did not drive pose, outfit, and bubble");

    // 5. POST /v1/events + deduplication + dead PID expiry + session persistence
    const auto myPid = std::uint32_t(GetCurrentProcessId());
    const auto ev1 = localHttp(port, "POST", "/v1/events", token,
        Json{{"agent", "test-agent"}, {"externalId", "ext-1"}, {"title", "测试外部任务"},
             {"state", "running"}, {"openUrl", "example://ext-1"}, {"pid", myPid}, {"ttlMs", 600000}}.dump());
    if (ev1.status != 200) throw std::runtime_error("LocalServer POST /v1/events failed");
    playback.agent.tick();
    if (playback.agent.state() != AgentState::running || playback.agent.sessionCount() != 1)
        throw std::runtime_error("Observed event did not update AgentPanel state");

    // Duplicate (agent, externalId) updates in place -> still 1 session, marks completed + unread
    const auto ev1Done = localHttp(port, "POST", "/v1/events", token,
        Json{{"agent", "test-agent"}, {"externalId", "ext-1"}, {"state", "completed"}, {"pid", myPid}}.dump());
    if (ev1Done.status != 200) throw std::runtime_error("LocalServer POST /v1/events update failed");
    playback.agent.tick();
    if (playback.agent.sessionCount() != 1 || !playback.agent.hasUnread())
        throw std::runtime_error("Duplicate observed event did not deduplicate or mark unread");

    // Dead PID observed session should be ignored / expired
    const auto evDead = localHttp(port, "POST", "/v1/events", token,
        Json{{"agent", "test-agent"}, {"externalId", "ext-dead"}, {"state", "running"}, {"pid", 99999999u}}.dump());
    if (evDead.status != 200) throw std::runtime_error("LocalServer POST /v1/events dead pid failed");
    playback.agent.tick();
    if (playback.agent.sessionCount() != 1)
        throw std::runtime_error("Observed session with dead PID was not rejected");

    // Session persistence round-trip
    playback.agent.reloadSessionsForTest();
    if (playback.agent.sessionCount() != 1)
        throw std::runtime_error("Persisted sessions.json did not reload cleanly");

    // 6. POST /v1/screen/capture privacy toggle + live PNG capture
    playback.localServer.setScreenCaptureAllowed(false);
    const auto capDenied = localHttp(port, "POST", "/v1/screen/capture", token, R"({"target":"screen","maxWidth":640})");
    if (capDenied.status != 403)
        throw std::runtime_error("LocalServer /v1/screen/capture did not enforce allowScreenCapture=false");
    playback.localServer.setScreenCaptureAllowed(true);
    const auto capOk = localHttp(port, "POST", "/v1/screen/capture", token, R"({"target":"screen","maxWidth":640})");
    if (capOk.status == 200) {
        if (!capOk.body.value("ok", false) ||
            capOk.body.value("width", 0) <= 0 || capOk.body.value("height", 0) <= 0)
            throw std::runtime_error("LocalServer POST /v1/screen/capture returned invalid metadata");
        const auto capPath = std::filesystem::u8path(capOk.body.value("path", std::string{}));
        std::ifstream pngIn(capPath, std::ios::binary);
        unsigned char sig[8]{};
        pngIn.read(reinterpret_cast<char*>(sig), 8);
        if (!pngIn || sig[0] != 0x89 || sig[1] != 'P' || sig[2] != 'N' || sig[3] != 'G')
            throw std::runtime_error("LocalServer /v1/screen/capture did not produce a valid PNG file");
    } else {
        // When smoke runs inside an isolated/headless Windows desktop (e.g. non-Default desktop),
        // GDI BitBlt on the inactive desktop cannot read display pixels. Only allow skip in that case.
        auto desktopName = [](HDESK desk) -> std::wstring {
            if (!desk) return {};
            wchar_t buf[256]{};
            DWORD needed = 0;
            if (!GetUserObjectInformationW(desk, UOI_NAME, buf, sizeof(buf), &needed)) return {};
            return buf;
        };
        const std::wstring threadDesk = desktopName(GetThreadDesktop(GetCurrentThreadId()));
        HDESK inputDeskHandle = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        const std::wstring inputDesk = desktopName(inputDeskHandle);
        if (inputDeskHandle) CloseDesktop(inputDeskHandle);
        if (threadDesk.empty() || inputDesk.empty() || threadDesk == inputDesk) {
            throw std::runtime_error("LocalServer POST /v1/screen/capture failed: status=" +
                std::to_string(capOk.status) + " body=" + capOk.body.dump());
        }
        std::puts("Agent smoke: skipped live BitBlt assertion on non-active desktop");
    }

    // 7. Fast voice command router
    const auto f1 = VoiceLoop::matchFastVoiceCommand("坐下。");
    const auto f2 = VoiceLoop::matchFastVoiceCommand("换女仆装！");
    const auto f3 = VoiceLoop::matchFastVoiceCommand("等下顺便帮我查一下日志再坐下");
    if (!f1 || f1->type != "motion" || f1->value != "seated" ||
        !f2 || f2->type != "outfit" || f2->value != "maid" || f3.has_value())
        throw std::runtime_error("VoiceLoop fast command matcher failed");

    std::puts("Agent smoke: verified LocalServer HTTP (/health, auth, /control, /memory + v1 migration, /events + dedup + dead-PID, /screen/capture), sessions.json persistence, and fast voice commands");
}
} // namespace zzz
