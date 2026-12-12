#include "desktop_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>
#include <stdexcept>
#include <utility>

namespace zzz {

namespace {
double smoothstep(double edge0, double edge1, double x)
{
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Speed up the long Phase-1 feet-planted hold (t=1.0..2.6s) so sitting down flows briskly
// into leg-crossing (~0.4s beat instead of ~1.6s pause), and make leg-crossing slightly snappier.
double seatTransitionSpeed(double t)
{
    const double rampIn = smoothstep(0.95, 1.15, t);
    const double rampOut = smoothstep(2.50, 2.75, t);
    return 1.0 + 3.2 * rampIn * (1.0 - rampOut) + 0.35 * rampOut;
}

double advanceSeatTransition(double current, double dt, bool forward)
{
    if (dt <= 0.0) return current;
    const int steps = std::clamp(int(std::ceil(dt / 0.02)), 1, 64);
    const double subDt = dt / double(steps);
    double t = current;
    for (int i = 0; i < steps; ++i) {
        const double dir = forward ? 1.0 : -1.0;
        const double v1 = seatTransitionSpeed(t);
        const double mid = std::clamp(t + dir * v1 * subDt * 0.5, 0.0, Scene::seatTransitionDuration);
        const double v2 = seatTransitionSpeed(mid);
        t = std::clamp(t + dir * v2 * subDt, 0.0, Scene::seatTransitionDuration);
    }
    return t;
}
} // namespace

DesktopPlayback::DesktopPlayback(const CharacterSpec& character, Renderer& renderer, Scene scene, IDXGIFactory2* factory,
    IDCompositionDevice* composition, IDCompositionVisual* root, IDCompositionVisual* visual, HWND avatar,
    const std::filesystem::path& assets, const std::filesystem::path& standingAssets,
    const std::filesystem::path& unifiedAssets, const ProfilePaths& profile, DesktopSettings initialSettings,
    bool seated, bool smokeTest)
    : character(character), renderer(renderer), factory(factory), composition(composition), root(root), visual(visual),
      assets(assets), standingAssets(standingAssets), unifiedAssets(unifiedAssets), profile(profile),
      settings(initialSettings), localServer(profile, smokeTest), agent(profile, assets, localServer),
      avatar(avatar), frameTimer(avatar), frameReady(renderer.device(), avatar),
      scenes(character.outfits.size() * 2), unifiedScenes(character.outfits.size()),
      seatTransition(seated ? Scene::seatTransitionDuration : 0.0),
      outfit(scene.outfit()), requestedSeated(seated), displayedSeated(seated),
      manualRestLocked(seated)
{
    composedPerspective = settings.avatarPerspective;
    renderer.setAvatarPerspective(settings.avatarPerspective);
    renderer.setWatermelonHelmet(settings.watermelonHelmet);
    localServer.setScreenCaptureAllowed(settings.allowScreenCapture);
    agent.applySettings(settings.workspacePersonaMode, settings.fastVoiceCommands);
    if (scene.hasUnifiedCamera()) {
        unifiedScenes.at(outfit).emplace(DesktopScene{std::move(scene), 0});
    } else {
        scenes.at(sceneIndex(outfit, seated)).emplace(DesktopScene{std::move(scene), 0});
    }
}

DesktopPlayback::~DesktopPlayback()
{
    if (trayReady) Shell_NotifyIconW(NIM_DELETE, &tray);
    if (trayIconOwned) DestroyIcon(trayIconOwned);
    if (controls) {
        unregisterHotkeys();
        DestroyWindow(controls);
    }
}

void DesktopPlayback::addTrayIcon()
{
    trayReady = Shell_NotifyIconW(NIM_ADD, &tray);
    if (trayReady) {
        tray.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &tray);
    }
}

void DesktopPlayback::unregisterHotkeys()
{
    if (hotkeyRegistered) UnregisterHotKey(controls, menuHotkeyId);
    if (voiceHotkeyRegistered) UnregisterHotKey(controls, voiceHotkeyId);
    if (clickThroughHotkeyRegistered) UnregisterHotKey(controls, clickThroughHotkeyId);
    hotkeyRegistered = voiceHotkeyRegistered = clickThroughHotkeyRegistered = false;
}

void DesktopPlayback::registerHotkeys()
{
    unregisterHotkeys();
    if (settingsDialog) return;
    const auto button = [&](int id, Hotkey key) {
        if (key.empty()) return false;
        return RegisterHotKey(controls, id, key.modifiers | MOD_NOREPEAT, key.key) != FALSE;
    };
    if (!settings.clickThrough) hotkeyRegistered = button(menuHotkeyId, settings.menu);
    voiceHotkeyRegistered = button(voiceHotkeyId, settings.voice);
    clickThroughHotkeyRegistered = button(clickThroughHotkeyId, settings.clickThroughHotkey);
    if ((!settings.clickThrough && !settings.menu.empty() && !hotkeyRegistered) ||
        (!settings.voice.empty() && !voiceHotkeyRegistered) ||
        (!settings.clickThroughHotkey.empty() && !clickThroughHotkeyRegistered))
        std::fputs("A menu, recording, or mouse-passthrough shortcut is unavailable. Change it from the pet or tray menu.\n", stderr);
}

bool DesktopPlayback::hasUnifiedSeat() const
{
    if (!unifiedAssets.empty()) return true;
    return std::any_of(unifiedScenes.begin(), unifiedScenes.end(),
        [](const auto& slot) { return slot.has_value(); });
}

DesktopPlayback::Clock::duration DesktopPlayback::frameInterval() const
{
    return std::chrono::ceil<Clock::duration>(std::chrono::duration<double>(1. / settings.frameRateLimit));
}

void DesktopPlayback::startFrames()
{
    lastFrame = Clock::now();
    frameTimer.schedule(frameInterval());
}

void DesktopPlayback::tickFrame()
{
    if (pendingFrame) return;
    const auto now = Clock::now();
    const auto interval = frameInterval();
    if (now - lastFrame >= interval) {
        lastFrame = now;
        move(avatar, std::chrono::duration<double>(now - started).count(), true);
    }
    if (!pendingFrame) frameTimer.schedule(lastFrame + interval - Clock::now());
}

void DesktopPlayback::finishPendingFrame(bool wait)
{
    if (!pendingFrame) return;
    if (!frameReady.completed()) {
        if (!wait) return;
        frameReady.wait();
    }
    const auto frame = *std::exchange(pendingFrame, std::nullopt);
    if (!IsIconic(avatar)) finishFrame(frame, true);
    frameTimer.schedule(lastFrame + frameInterval() - Clock::now());
}

std::size_t DesktopPlayback::alternateOutfit() const
{
    return character.outfits.size() > 1 ? (outfit + 1) % character.outfits.size() : outfit;
}

DesktopPlayback::DesktopScene& DesktopPlayback::loadVrmScene(std::size_t selected, bool seated)
{
    auto& cached = scenes.at(sceneIndex(selected, seated));
    if (!cached) {
        auto scene = loadCharacterScene(character, assets, selected, seated ? std::filesystem::path{} : standingAssets);
        const auto index = renderer.addScene(scene);
        cached.emplace(DesktopScene{std::move(scene), index});
    }
    return *cached;
}

DesktopPlayback::DesktopScene& DesktopPlayback::getVrmStandingScene()
{
    auto& active = loadVrmScene(outfit, false);
    if (!scenes.at(sceneIndex(outfit, true))) {
        const auto& other = loadVrmScene(outfit, true);
        renderer.shareFraming(active.gpuIndex, other.gpuIndex);
    }
    return active;
}

DesktopPlayback::DesktopScene& DesktopPlayback::loadUnifiedScene(std::size_t selected)
{
    auto& cached = unifiedScenes.at(selected);
    if (!cached) {
        auto loaded = zzz::loadUnifiedScene(character, unifiedAssets, selected, assets);
        const auto index = renderer.addScene(loaded);
        cached.emplace(DesktopScene{std::move(loaded), index});
    }
    return *cached;
}

DesktopPlayback::DesktopScene& DesktopPlayback::getUnifiedScene()
{
    auto& active = loadUnifiedScene(outfit);
    const auto otherOutfit = alternateOutfit();
    if (otherOutfit != outfit && !unifiedScenes.at(otherOutfit)) {
        const auto& other = loadUnifiedScene(otherOutfit);
        renderer.shareFraming(active.gpuIndex, other.gpuIndex);
    }
    return active;
}

DesktopPlayback::DesktopScene& DesktopPlayback::getScene(bool seated)
{
    if (hasUnifiedSeat()) return getUnifiedScene();
    auto& active = loadVrmScene(outfit, seated);
    if (!standingAssets.empty() && !scenes.at(sceneIndex(outfit, !seated))) {
        const auto& other = loadVrmScene(outfit, !seated);
        renderer.shareFraming(active.gpuIndex, other.gpuIndex);
    }
    return active;
}

void DesktopPlayback::setAvatarPerspective(bool enabled)
{
    if (settings.avatarPerspective == enabled) return;
    finishPendingFrame(true);
    auto changed = settings;
    changed.avatarPerspective = enabled;
    saveWindowSettings(character, profile, changed);
    settings = changed;
    renderer.setAvatarPerspective(settings.avatarPerspective);
    seatedReference.reset();
    if (settingsDialog) settingsDraft.avatarPerspective = settings.avatarPerspective;
    headPat = {};
    hitRegionDirty = true;
    move(avatar, lastSeatSeconds.value_or(elapsed()));
}

void DesktopPlayback::setWatermelonHelmet(bool enabled)
{
    if (settings.watermelonHelmet == enabled) return;
    finishPendingFrame(true);
    auto changed = settings;
    changed.watermelonHelmet = enabled;
    saveWindowSettings(character, profile, changed);
    settings = changed;
    renderer.setWatermelonHelmet(settings.watermelonHelmet);
    if (settingsDialog) settingsDraft.watermelonHelmet = settings.watermelonHelmet;
    hitRegionDirty = true;
    move(avatar, lastSeatSeconds.value_or(elapsed()));
}

void DesktopPlayback::zoom(int delta, POINT cursor)
{
    if (settings.clickThrough || pickup.held || menuOpen || settingsDialog || WindowFromPoint(cursor) != avatar)
        return;
    auto changed = settings;
    changed.avatarScale = std::clamp(settings.avatarScale + .1f * delta / WHEEL_DELTA,
        DesktopSettings::minAvatarScale, DesktopSettings::maxAvatarScale);
    if (changed.avatarScale == settings.avatarScale) return;
    finishPendingFrame(true);
    saveWindowSettings(character, profile, changed);
    settings = changed;
    headPat = {};
    move(avatar, elapsed());
}

void DesktopPlayback::setTopmost()
{
    SetWindowPos(avatar, settings.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void DesktopPlayback::placeFpsOverlay()
{
    if (settings.showFps) fpsOverlay.place(avatar, settings.clickThrough ? layer.handle() : avatar);
    else fpsOverlay.hide();
}

void DesktopPlayback::setClickThrough(bool enabled)
{
    if (enabled && !trayReady) {
        const std::wstring caption(character.displayNameWide);
        MessageBoxW(avatar, L"Windows 托盘尚未就绪，暂时无法开启鼠标穿透。", caption.c_str(), MB_OK | MB_ICONWARNING);
        return;
    }
    finishPendingFrame(true);
    settings.clickThrough = enabled;
    if (enabled) {
        agent.stopVoice();
        if (settingsDialog) closeSettings();
        if (pointerDrag) endPointerDrag();
        else finishMovement(elapsed());
        headPat = {};
        if (GetCapture() == avatar) ReleaseCapture();
        registerHotkeys();
        move(avatar, elapsed());
        ShowWindow(avatar, SW_HIDE);
    } else {
        hitRegionDirty = true;
        ShowWindow(avatar, SW_SHOWNOACTIVATE);
        move(avatar, elapsed());
        layer.hide();
        registerHotkeys();
    }
}

void DesktopPlayback::createBackdrop()
{
    const auto background = makeSwapChain(renderer, factory, 1, 1);
    constexpr std::array<std::uint8_t, 4> pixel{33, 26, 23, 255}; // BGRA
    rhi::TextureDesc desc;
    desc.size = {1, 1, 1};
    desc.format = rhi::Format::BGRA8Unorm;
    desc.mipCount = 1;
    desc.usage = rhi::TextureUsage::CopySource;
    desc.defaultState = rhi::ResourceState::CopySource;
    const rhi::SubresourceData data{pixel.data(), pixel.size(), pixel.size()};
    const auto color = renderer.device()->createTexture(desc, &data);
    if (!color) throw std::runtime_error("Could not create the window background color");
    const auto buffer = getBackBuffer(renderer, background.Get(), background->GetCurrentBackBufferIndex(), 1, 1);
    const auto encoder = renderer.queue()->createCommandEncoder();
    const rhi::SubresourceRange level{0, 1, 0, 1};
    encoder->copyTexture(buffer, level, {}, color, level, {}, {1, 1, 1});
    encoder->setTextureState(buffer, rhi::ResourceState::Present);
    check(renderer.queue()->submit(encoder->finish()), "upload the window background");
    check(background->Present(0, 0), "present the window background");
    check(composition->CreateVisual(&backdrop), "create the window background visual");
    check(backdrop->SetContent(background.Get()), "attach the window background color");
}

void DesktopPlayback::sizeBackdrop(WindowSize size)
{
    const D2D_MATRIX_3X2_F transform{float(size.width), 0, 0, float(size.height), 0, 0};
    check(backdrop->SetTransform(transform), "size the window background");
}

void DesktopPlayback::changeFrame()
{
    finishPendingFrame(true);
    POINT origin{};
    ClientToScreen(avatar, &origin);
    framed = !framed;
    const auto exStyle = (GetWindowLongPtrW(avatar, GWL_EXSTYLE) & ~(WS_EX_APPWINDOW | WS_EX_TOOLWINDOW)) |
        (framed ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW);
    const DWORD style = WS_VISIBLE | (framed ? captionedAvatarStyle : WS_POPUP);
    SetWindowLongPtrW(avatar, GWL_EXSTYLE, exStyle);
    SetWindowLongPtrW(avatar, GWL_STYLE, style);
    if (framed) {
        if (!backdrop) createBackdrop();
        sizeBackdrop(avatarClientSize);
        check(root->AddVisual(backdrop.Get(), FALSE, visual), "show the window background");
        SetWindowRgn(avatar, nullptr, TRUE);
    } else {
        check(root->RemoveVisual(backdrop.Get()), "hide the window background");
    }
    hitRegionDirty = true;
    const auto frame = avatarWindowFrame(style, DWORD(exStyle), GetDpiForWindow(avatar));
    auto top = origin.y + frame.top;
    MONITORINFO monitor{sizeof(monitor)};
    if (framed && GetMonitorInfoW(MonitorFromWindow(avatar, MONITOR_DEFAULTTONEAREST), &monitor))
        top = std::max(top, monitor.rcWork.top);
    if (!SetWindowPos(avatar, nullptr, origin.x + frame.left, top, frame.right - frame.left,
            frame.bottom - frame.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED))
        throw std::runtime_error("Could not set the desktop pet window frame");
    move(avatar, elapsed());
    check(composition->Commit(), "commit the window frame");
}

void DesktopPlayback::wear(std::size_t next, bool preserveDialogue)
{
    if (next >= character.outfits.size()) return;
    if (settings.outfit != next) {
        auto changed = settings;
        changed.outfit = next;
        saveWindowSettings(character, profile, changed);
        settings = changed;
    }
    if (outfit == next) return;
    outfit = next;
    headPat = {};
    if (!preserveDialogue) {
        if (speech) speech->outfitChanged();
    }
}

std::string DesktopPlayback::currentPoseLabel() const
{
    if (manualIdle && manualIdle->slot < character.standingIdles.size()) {
        const auto id = character.standingIdles[manualIdle->slot].clipName;
        if (id == "campus") return "城市站立";
        if (id == "relaxed") return "抱臂放松";
        if (id == "thinking") return "托腮思考";
        if (id == "curious") return "抬手轻动";
        return std::string(id);
    }
    if (manualRestLocked) return requestedSeated ? "坐下休息" : "站立";
    return requestedSeated ? "自动轮播（当前坐下休息）" : "自动轮播（当前站立）";
}

void DesktopPlayback::executeChatAction(const PetAction& action)
{
    if (action.type == "outfit") {
        if (const auto idx = character.findOutfitIndex(action.value))
            wear(*idx, true);
    } else if (action.type == "motion") {
        if (action.value == "auto") select(stopMotion);
        else if (action.value == "seated") select(playSeated);
        else if (action.value == "stand") select(playStand);
        else {
            for (std::size_t i = 0; i < character.standingIdles.size(); ++i) {
                if (character.standingIdles[i].clipName == action.value) {
                    select(playIdleBase + UINT(i));
                    break;
                }
            }
        }
    }
}

void DesktopPlayback::select(UINT action, bool fromTray)
{
    if (settings.clickThrough && (!fromTray || (action != toggleClickThrough && action != exitApp &&
        action != toggleTopmost && action != toggleFps))) return;
    if (action >= wearOutfitBase && action < wearOutfitBase + character.outfits.size()) {
        wear(action - wearOutfitBase);
        return;
    }
    if (action >= playIdleBase && action < playIdleBase + character.standingIdles.size()) {
        if (!standingAssets.empty()) {
            manualIdle = ManualIdle{action - playIdleBase, elapsed()};
            manualRestLocked = false;
            requestedSeated = false;
        }
        return;
    }
    switch (action) {
    case exitApp: DestroyWindow(avatar); break;
    case toggleRest:
        if (canStand()) {
            if (requestedSeated) {
                requestedSeated = false;
                manualIdle.reset();
                manualRestLocked = false;
                autoIdleOffset = lastSeatSeconds.value_or(elapsed());
            } else {
                requestedSeated = true;
                manualIdle.reset();
                manualRestLocked = true;
            }
        }
        break;
    case playSeated:
        if (canStand()) {
            requestedSeated = true;
            manualIdle.reset();
            manualRestLocked = true;
        }
        break;
    case playStand:
        if (canStand()) {
            requestedSeated = false;
            manualIdle.reset();
            manualRestLocked = false;
            autoIdleOffset = lastSeatSeconds.value_or(elapsed());
        }
        break;
    case togglePerspective:
        if (!settings.clickThrough)
            setAvatarPerspective(!settings.avatarPerspective);
        break;
    case toggleWatermelonHelmet:
        if (!settings.clickThrough)
            setWatermelonHelmet(!settings.watermelonHelmet);
        break;
    case stopMotion:
        if (manualIdle || manualRestLocked) {
            manualIdle.reset();
            manualRestLocked = false;
            autoIdleOffset = lastSeatSeconds.value_or(elapsed());
            resumeAt = elapsed() + restAfterDrag;
        }
        break;
    case toggleTopmost:
        settings.topmost = !settings.topmost;
        setTopmost();
        saveWindowSettings(character, profile, settings);
        break;
    case toggleClickThrough:
        setClickThrough(!settings.clickThrough);
        saveWindowSettings(character, profile, settings);
        break;
    case toggleFrame: changeFrame(); break;
    case toggleFps: {
        auto changed = settings;
        changed.showFps = !changed.showFps;
        saveWindowSettings(character, profile, changed);
        settings = changed;
        if (settingsDialog) settingsDraft.showFps = settings.showFps;
        placeFpsOverlay();
        break;
    }
    case openSettings: showSettings(SettingsTab::general); break;
    }
}

void DesktopPlayback::menu(std::optional<POINT> position, bool fromTray)
{
    if ((!fromTray && (settings.clickThrough || settingsDialog)) || menuOpen) return;
    const auto popup = CreatePopupMenu();
    if (!popup) return;
    if (!settings.clickThrough) {
        AppendMenuW(popup, MF_STRING, openSettings, L"设置…");
        AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    }
    if (!fromTray) {
        if (canStand()) {
            if (const auto motions = CreatePopupMenu()) {
                const bool autoCycle = !manualIdle && !manualRestLocked;
                AppendMenuW(motions, MF_STRING | (autoCycle ? MF_CHECKED : 0), stopMotion, L"自动轮播");
                AppendMenuW(motions, MF_SEPARATOR, 0, nullptr);
                if (!standingAssets.empty() && !character.standingIdles.empty()) {
                    for (std::size_t slot = 0; slot < character.standingIdles.size(); ++slot) {
                        const std::wstring label(character.standingIdles[slot].menuLabel);
                        AppendMenuW(motions, MF_STRING, playIdleBase + slot, label.c_str());
                    }
                }
                AppendMenuW(motions, MF_STRING, playSeated, L"坐下休息\tSpace");
                AppendMenuW(motions, MF_STRING, playStand, L"站起来\tSpace");
                UINT selectedMotion = 0;
                if (manualIdle) selectedMotion = UINT(playIdleBase + manualIdle->slot);
                else if (manualRestLocked) selectedMotion = requestedSeated ? playSeated : playStand;
                if (selectedMotion) CheckMenuRadioItem(motions, playIdleBase, playStand, selectedMotion, MF_BYCOMMAND);
                if (!AppendMenuW(popup, MF_POPUP, UINT_PTR(motions), L"播放动作")) DestroyMenu(motions);
            }
            AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
        }
        for (std::size_t i = 0; i < character.outfits.size(); ++i) {
            const std::wstring label(character.outfits[i].menuLabel);
            AppendMenuW(popup, MF_STRING, wearOutfitBase + i, label.c_str());
        }
        if (!character.outfits.empty()) {
            CheckMenuRadioItem(popup, wearOutfitBase, wearOutfitBase + UINT(character.outfits.size() - 1),
                wearOutfitBase + UINT(outfit), MF_BYCOMMAND);
        }
        AppendMenuW(popup, MF_STRING | (settings.watermelonHelmet ? MF_CHECKED : 0),
            toggleWatermelonHelmet, L"西瓜头盔");
        AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    }
    if (!settings.clickThrough) {
        AppendMenuW(popup, MF_STRING, toggleFrame, framed ? L"恢复透明桌宠" : L"显示窗口边框");
        AppendMenuW(popup, MF_STRING | (settings.avatarPerspective ? MF_CHECKED : 0),
            togglePerspective, L"透视镜头");
    }
    AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(popup, MF_STRING | (settings.showFps ? MF_CHECKED : 0), toggleFps, L"显示帧率");
    AppendMenuW(popup, MF_STRING | (settings.topmost ? MF_CHECKED : 0), toggleTopmost, L"置顶显示");
    AppendMenuW(popup, MF_STRING | (settings.clickThrough ? MF_CHECKED : 0), toggleClickThrough, L"鼠标穿透（锁定操作）");
    AppendMenuW(popup, MF_STRING, exitApp, L"退出 ZZZ-Ellen-DesktopPet");
    POINT cursor{};
    GetCursorPos(&cursor);
    const auto where = position.value_or(cursor);
    const auto owner = fromTray ? controls : avatar;
    SetForegroundWindow(owner);
    menuOpen = true;
    const auto action = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        where.x, where.y, 0, owner, nullptr);
    menuOpen = false;
    DestroyMenu(popup);
    PostMessageW(owner, WM_NULL, 0, 0);
    select(action, fromTray);
}

void DesktopPlayback::replaceSwapChain(int imageWidth, int imageHeight)
{
    chain = makeSwapChain(renderer, factory, imageWidth, imageHeight);
    check(visual->SetContent(chain.Get()), "attach transparent image");
    for (UINT i = 0; i < backBuffers.size(); ++i)
        backBuffers[i] = getBackBuffer(renderer, chain.Get(), i, imageWidth, imageHeight);
}

POINT DesktopPlayback::canvasToClient(int x, int y) const
{
    return {displayedImage.left + (x - image.x) * (displayedImage.right - displayedImage.left) / image.width,
        displayedImage.top + (y - image.y) * (displayedImage.bottom - displayedImage.top) / image.height};
}

WindowSize DesktopPlayback::projectionForScale(float scale) const
{
    if (seatedReference) {
        // The seated-only camera frames the chair more closely without the shared standing rig.
        const auto maxScale = DesktopSettings::maxAvatarScale;
        scale *= std::min({1.f, avatarClientSize.width / (seatedReference->width * maxScale),
            avatarClientSize.height / (seatedReference->height * maxScale)});
    }
    return projectionAtScale(scale);
}

WindowSize DesktopPlayback::prepareComposition(const DesktopScene& active, WindowPose pose)
{
    if (active.scene.hasUnifiedCamera()) {
        const int targetHeight = std::clamp(
            alignedCropExtent(int(std::lround(588.f * settings.avatarScale))),
            320, avatarClientSize.height);
        const int targetWidth = std::clamp(
            alignedCropExtent(int(std::lround(float(targetHeight) * float(avatarClientSize.width) / float(avatarClientSize.height)))),
            224, avatarClientSize.width);
        const WindowSize next = projectionForScale(settings.avatarScale);
        renderer.setAvatarPerspective(settings.avatarPerspective);
        if (renderer.canvasWidth() != targetWidth || renderer.canvasHeight() != targetHeight ||
            windowPose != pose || outfit != composedOutfit ||
            composedPerspective != settings.avatarPerspective) {
            if (renderer.canvasWidth() != targetWidth || renderer.canvasHeight() != targetHeight)
                renderer.resize(targetWidth, targetHeight);
            windowPose = pose;
            composedOutfit = outfit;
            composedPerspective = settings.avatarPerspective;
        }
        return next;
    }
    std::optional<std::size_t> pairedCropScene;
    if (!canStand()) {
        const auto other = alternateOutfit();
        if (other != outfit) pairedCropScene = loadVrmScene(other, true).gpuIndex;
        if (!seatedReference) {
            renderer.resize(desktopReferenceWidth, desktopReferenceHeight, active.gpuIndex, false, pairedCropScene);
            seatedReference = renderer.renderArea();
        }
    }
    const auto next = projectionForScale(settings.avatarScale);
    if (next != projectionSize || windowPose != pose || outfit != composedOutfit ||
        composedPerspective != settings.avatarPerspective) {
        renderer.setAvatarPerspective(settings.avatarPerspective);
        const auto longest = std::max(next.width, next.height);
        const auto limit = std::max(longest, 2048);
        const auto canvasWidth = std::max(1, next.width * 2048 / limit);
        const auto canvasHeight = std::max(1, next.height * 2048 / limit);
        renderer.resize(canvasWidth, canvasHeight, active.gpuIndex, pose == WindowPose::pickup, pairedCropScene);
        windowPose = pose;
        composedOutfit = outfit;
        composedPerspective = settings.avatarPerspective;
    }
    renderer.coverPose(active.scene, active.gpuIndex);
    return next;
}

void DesktopPlayback::placeComposition(WindowSize next, bool unifiedFrame)
{
    const auto area = renderer.renderArea();
    const auto center = seatedReference ? POINT{seatedReference->x + seatedReference->width / 2,
        seatedReference->y + seatedReference->height / 2} : avatarProjectionCenter;
    const POINT offset{
        MulDiv(center.x, next.width, desktopReferenceWidth) - avatarClientSize.width / 2,
        MulDiv(center.y, next.height, desktopReferenceHeight) - avatarClientSize.height / 2};
    windowOffset = offset;
    if (unifiedFrame) {
        const int left = (avatarClientSize.width - area.width) / 2;
        const int top = (avatarClientSize.height - area.height) / 2;
        const RECT nextDisplay{left, top, left + area.width, top + area.height};
        const bool renderSizeChanged = area.width != image.width || area.height != image.height;
        if (area == image && next == projectionSize && EqualRect(&displayedImage, &nextDisplay)) return;
        image = area;
        displayedImage = nextDisplay;
        const D2D_MATRIX_3X2_F transform{1.f, 0.f, 0.f, 1.f, float(left), float(top)};
        check(visual->SetTransform(transform), "place unified composition in the window");
        compositionDirty = true;
        if (renderSizeChanged) {
            const auto title = std::format(L"{} · 窗口 {}×{} · 渲染 {}×{}",
                character.windowTitle, avatarClientSize.width, avatarClientSize.height, area.width, area.height);
            SetWindowTextW(avatar, title.c_str());
        }
        projectionSize = next;
        hitRegionDirty = true;
        return;
    }
    const auto canvas = canvasSize();
    const auto x = [&](int value) { return MulDiv(value, next.width, canvas.width); };
    const auto y = [&](int value) { return MulDiv(value, next.height, canvas.height); };
    const RECT nextDisplay{x(area.x) - offset.x, y(area.y) - offset.y,
        x(area.x + area.width) - offset.x, y(area.y + area.height) - offset.y};
    if (area == image && next == projectionSize && EqualRect(&displayedImage, &nextDisplay)) return;
    const bool renderSizeChanged = area.width != image.width || area.height != image.height;
    image = area;
    displayedImage = nextDisplay;
    const float scaleX = float(next.width) / canvas.width, scaleY = float(next.height) / canvas.height;
    const D2D_MATRIX_3X2_F transform{scaleX, 0, 0, scaleY,
        area.x * scaleX - offset.x, area.y * scaleY - offset.y};
    check(visual->SetTransform(transform), "place composition in the window");
    compositionDirty = true;
    if (renderSizeChanged) {
        const auto title = std::format(L"{} · 窗口 {}×{} · 渲染 {}×{}",
            character.windowTitle, avatarClientSize.width, avatarClientSize.height, area.width, area.height);
        SetWindowTextW(avatar, title.c_str());
    }
    projectionSize = next;
    hitRegionDirty = true;
}

void DesktopPlayback::present()
{
    check(chain->Present(1, 0), "present desktop image");
    if (compositionDirty) {
        // The first image must be ready before DWM sees a replacement swap chain.
        check(composition->Commit(), "commit the window size");
        compositionDirty = false;
    }
}

void DesktopPlayback::beginMovement(double seconds)
{
    if (settings.clickThrough || movingAvatar) return;
    movingAvatar = true;
    pickup.setHeld(seconds, true);
    headPat = {};
    if (speech) speech->react(VoiceTrigger::drag, seconds);
}

void DesktopPlayback::finishMovement(double seconds)
{
    if (pickup.held) resumeAt = seconds + restAfterDrag;
    pickup.setHeld(seconds, false);
    if (std::exchange(movingAvatar, false) && speech && !settings.clickThrough)
        speech->react(VoiceTrigger::place, seconds);
}

bool DesktopPlayback::startPointerDrag(POINT cursor)
{
    if (settings.clickThrough) return false;
    RECT bounds{};
    if (!GetWindowRect(avatar, &bounds)) return false;
    SetCapture(avatar);
    if (GetCapture() != avatar) return false;
    pointerDrag = PointerDrag{cursor, cursor, {bounds.left, bounds.top}};
    if (!framed) pickup.setHeld(elapsed(), true);
    return true;
}

void DesktopPlayback::dragPointerTo(POINT cursor)
{
    auto& drag = *pointerDrag;
    if (cursor.x == drag.last.x && cursor.y == drag.last.y) return;
    drag.last = cursor;
    beginMovement(elapsed());
    // The transparent margin may extend beyond the monitor during the drag and after release.
    SetWindowPos(avatar, nullptr, drag.origin.x + cursor.x - drag.start.x,
        drag.origin.y + cursor.y - drag.start.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void DesktopPlayback::endPointerDrag(bool cancel)
{
    const auto drag = std::exchange(pointerDrag, std::nullopt);
    if (!drag) return;
    if (GetCapture() == avatar) ReleaseCapture();
    if (cancel && movingAvatar)
        SetWindowPos(avatar, nullptr, drag->origin.x, drag->origin.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    finishMovement(elapsed());
}

void DesktopPlayback::observeHead(const DesktopScene& active, const Scene* headScene, double seconds)
{
    if (settings.clickThrough || pickup.held || menuOpen || settingsDialog) {
        headPat = {};
        return;
    }
    const auto head = (headScene ? headScene : &active.scene)->headTarget();
    POINT cursor{};
    if (!head || !GetCursorPos(&cursor) || WindowFromPoint(cursor) != avatar || !ScreenToClient(avatar, &cursor)) {
        headPat = {};
        return;
    }
    const auto projected = renderer.projectHead(*head, active.gpuIndex);
    const float xScale = float(displayedImage.right - displayedImage.left) / image.width;
    const float yScale = float(displayedImage.bottom - displayedImage.top) / image.height;
    const HeadPat::Point relative{
        cursor.x - displayedImage.left - (projected[0] - image.x) * xScale,
        cursor.y - displayedImage.top - (projected[1] - image.y) * yScale};
    if (headPat.sample(relative, projected[2] * std::min(xScale, yScale), seconds))
        speech->react(VoiceTrigger::head, seconds);
}

void DesktopPlayback::updateSpeechBubble(const DesktopScene& active, const Scene* headScene)
{
    const auto bubbleText = agent.bubbleText();
    if (bubbleText.empty() || IsIconic(avatar)) {
        speechBubble.hide();
        return;
    }
    POINT origin{};
    if (!ClientToScreen(avatar, &origin)) {
        speechBubble.hide();
        return;
    }
    const ReplyBubbleState bubble{std::wstring(bubbleText), (std::uint64_t{1} << 63) | agent.revision(), 1.f};
    int headX = origin.x + (displayedImage.left + displayedImage.right) / 2;
    int headY = origin.y + displayedImage.top + (displayedImage.bottom - displayedImage.top) / 5;
    int headRadius = 36;
    const auto head = (headScene ? headScene : &active.scene)->headTarget();
    if (head && image.width > 0 && image.height > 0) {
        const auto projected = renderer.projectHead(*head, active.gpuIndex);
        const float xScale = float(displayedImage.right - displayedImage.left) / image.width;
        const float yScale = float(displayedImage.bottom - displayedImage.top) / image.height;
        headX = origin.x + displayedImage.left + int(std::lround((projected[0] - image.x) * xScale));
        headY = origin.y + displayedImage.top + int(std::lround((projected[1] - image.y) * yScale));
        headRadius = std::max(16, int(std::lround(projected[2] * std::min(xScale, yScale))));
    }
    const HWND owner = settings.clickThrough ? layer.handle() : avatar;
    speechBubble.update(avatar, owner, {headX, headY}, headRadius,
        character.displayNameWide, bubble.text, bubble.revision, bubble.alpha, settings.topmost);
}

void DesktopPlayback::updateAgentControls(double seconds)
{
    const bool enabled = settings.agentEnabled && !IsIconic(avatar);
    if (!enabled) {
        agent.updateControls(avatar, settings.topmost, false);
        return;
    }
    if (settings.clickThrough) {
        agent.updateControls(avatar, settings.topmost, true, /*hideDock=*/ true);
        return;
    }
    std::uint64_t layoutKey = 14695981039346656037ull;
    const auto mix = [&](std::int64_t v) {
        layoutKey ^= static_cast<std::uint64_t>(v);
        layoutKey *= 1099511628211ull;
    };
    mix(displayedImage.left);
    mix(displayedImage.top);
    mix(displayedImage.right);
    mix(displayedImage.bottom);
    mix(displayedSeated ? 1 : 0);
    mix(framed ? 1 : 0);
    mix(settings.avatarPerspective ? 1 : 0);

    const bool inSeatTransition = hasUnifiedSeat() &&
        seatTransition > 1e-4 && seatTransition < Scene::seatTransitionDuration - 1e-4;
    const bool freezeAnchor = pickup.held || movingAvatar || pointerDrag.has_value() ||
        hitRegionSuspended || hitRegionExpanded || pickup.weight(seconds) > 0.f ||
        seconds < resumeAt || inSeatTransition;
    agent.updateControls(avatar, settings.topmost, true, false, layoutKey, freezeAnchor);
}

void DesktopPlayback::move(HWND window, double seconds, bool deferReadback)
{
    finishPendingFrame(true);
    agent.setDesktopContext(std::string(character.outfit(outfit).displayNameUtf8), currentPoseLabel());
    agent.setSettingsOpen(settingsDialog != nullptr);
    agent.tick();
    for (const auto& action : agent.takeActions()) executeChatAction(action);
    if (agent.takeSettingsToggleRequest()) {
        if (settingsDialog) closeSettings();
        else showSettings(SettingsTab::agent);
    }
    if (agent.takeCloseSettingsRequest()) closeSettings();
    if (settingsDialog) drawSettings();
    if (agent.takeCloseSettingsRequest()) closeSettings();
    if (IsIconic(window)) {
        agent.updateControls(avatar, settings.topmost, false);
        speechBubble.hide();
        return;
    }

    const bool useUnified = hasUnifiedSeat();
    const bool inVrmPickup = !standingAssets.empty() &&
        (pickup.held || pickup.weight(seconds) > 0.f || seconds < resumeAt);
    const bool inManualIdle = !standingAssets.empty() && manualIdle.has_value() && !inVrmPickup;
    auto standingIdle = manualIdle;
    if (!standingIdle && !inVrmPickup) {
        std::string_view clip;
        if (agent.state() == AgentState::running) clip = "thinking";
        else if (agent.state() == AgentState::waiting) clip = "curious";
        else if (agent.state() == AgentState::completed) clip = "relaxed";
        if (!clip.empty()) {
            const auto idle = std::find_if(character.standingIdles.begin(), character.standingIdles.end(),
                [&](const auto& candidate) { return candidate.clipName == clip; });
            if (idle != character.standingIdles.end())
                standingIdle = ManualIdle{std::size_t(idle - character.standingIdles.begin()),
                    std::max(0.0, seconds - agent.stateAge())};
        }
    }

    DesktopScene* activePtr = nullptr;
    const Scene* headScene = nullptr;
    std::optional<ActorOverlay> actorOverlay;
    bool seated = false;
    auto pose = WindowPose::standing;
    const MouthPose mouth = speech ? speech->update(seconds).mouth : MouthPose{};

    if (useUnified) {
        auto& active = getUnifiedScene();
        activePtr = &active;
        headScene = &active.scene;
        const double dt = lastSeatSeconds ? std::max(0.0, seconds - *lastSeatSeconds) : 0.0;
        lastSeatSeconds = seconds;
        double standingTime = seconds;
        const bool holdingStandingPickup = pickup.held || pickup.weight(seconds) > 0.f;
        if (!standingAssets.empty() && !manualIdle && !manualRestLocked && !inVrmPickup && !holdingStandingPickup) {
            const double autoSeconds = std::max(0.0, seconds - autoIdleOffset);
            const double cycleIndex = std::floor(autoSeconds / 150.0);
            const double cyclePhase = std::fmod(autoSeconds, 150.0);
            const int slot5 = std::clamp(int(cyclePhase / 30.0), 0, 4);
            requestedSeated = (slot5 == 4);
            standingTime = cycleIndex * 120.0 + std::min(cyclePhase, 119.999);
        }
        if (inVrmPickup) {
            seatTransition = 0.0;
        } else {
            seatTransition = advanceSeatTransition(seatTransition, dt, requestedSeated);
        }

        const bool atStanding = seatTransition <= 1e-4;
        const bool atSeated = seatTransition >= Scene::seatTransitionDuration - 1e-4;
        const bool useStandingActor = !standingAssets.empty() &&
            (inVrmPickup || (atStanding && !requestedSeated));

        if (speech && atStanding && !requestedSeated && !inVrmPickup && !standingIdle) {
            const auto [slot, phase] = Scene::standingIdle(standingTime);
            if (standingTime < 30 || phase >= 1) speech->observeIdle(slot, seconds);
        }
        active.scene.setWatermelonHelmet(settings.watermelonHelmet);
        active.scene.animateSeatTransition(useStandingActor ? 0.0 : seatTransition, seconds,
            useStandingActor ? MouthPose{} : mouth);

        if (useStandingActor) {
            auto& vrm = getVrmStandingScene();
            const auto offset = active.scene.standingRootOffset();
            float standingYaw = 0.f;
            if (const auto& cam = active.scene.unifiedCamera()) {
                standingYaw = std::atan2(cam->position[0] - offset[0], cam->position[2] - offset[2]);
            }
            vrm.scene.setWatermelonHelmet(settings.watermelonHelmet);
            vrm.scene.setStandingPlacement(offset, standingYaw);
            vrm.scene.animateStanding(seconds, pickup, mouth, true, standingIdle, standingTime);
            const bool heldOrBlending = pickup.held || pickup.weight(seconds) > 0.f;
            actorOverlay = ActorOverlay{&vrm.scene, vrm.gpuIndex, true};
            headScene = &vrm.scene;
            seated = false;
            pose = heldOrBlending ? WindowPose::pickup : WindowPose::standing;
        } else {
            seated = atSeated || (requestedSeated && !atStanding);
            pose = seated ? WindowPose::seated : WindowPose::standing;
        }
    } else if (inVrmPickup || inManualIdle) {
        lastSeatSeconds = seconds;
        auto& active = getVrmStandingScene();
        activePtr = &active;
        headScene = &active.scene;
        active.scene.setWatermelonHelmet(settings.watermelonHelmet);
        active.scene.animateStanding(seconds, pickup, mouth, true, standingIdle);
        seated = false;
        pose = (pickup.held || pickup.weight(seconds) > 0.f) ? WindowPose::pickup : WindowPose::standing;
    } else {
        lastSeatSeconds = seconds;
        seated = !canStand() || (requestedSeated && !pickup.held && !manualIdle && seconds >= resumeAt);
        auto& active = getScene(seated);
        activePtr = &active;
        headScene = &active.scene;
        if (speech && !seated && !pickup.held && !standingIdle && seconds >= resumeAt) {
            const auto [slot, phase] = Scene::standingIdle(seconds);
            if (seconds < 30 || phase >= 1) speech->observeIdle(slot, seconds);
        }
        active.scene.setWatermelonHelmet(settings.watermelonHelmet);
        if (seated) active.scene.animateSeated(seconds, mouth);
        else active.scene.animateStanding(seconds, pickup, mouth, true, standingIdle);
        pose = seated ? WindowPose::seated : WindowPose::standing;
        if (!seated && (pickup.held || pickup.weight(seconds) > 0.f)) pose = WindowPose::pickup;
    }

    auto& active = *activePtr;
    const bool unifiedFrame = active.scene.hasUnifiedCamera();
    const bool transparentPickup = !framed && !settings.clickThrough &&
        (pose == WindowPose::pickup || seconds < resumeAt);
    const bool suspendHitRegion = transparentPickup && pickup.held;
    const auto projection = prepareComposition(active, pose);
    const bool needsRegion = !framed && !settings.clickThrough && !suspendHitRegion;
    // Present one fresh release frame before restoring the region if the last held frame skipped readback.
    const bool holdRegionOpen = suspendHitRegion || (needsRegion && hitRegionSuspended && !maskCurrent);
    const auto area = renderer.renderArea();
    if (!chain || area.width != image.width || area.height != image.height)
        replaceSwapChain(area.width, area.height);
    auto* presentation = settings.clickThrough ? nullptr : backBuffers.at(chain->GetCurrentBackBufferIndex()).get();
    const PendingFrame frame{.scene = &active, .headScene = headScene, .projection = projection, .seconds = seconds,
        .seated = seated, .handlePickup = transparentPickup,
        .needsRegion = needsRegion, .holdRegionOpen = holdRegionOpen,
        .unifiedFrame = unifiedFrame};
    std::optional<FrameSignal> signal;
    if (deferReadback && needsRegion) signal = frameReady.nextSignal();
    renderer.render(&active.scene, active.gpuIndex, false, needsRegion, presentation, signal, actorOverlay);
    if (signal && !frameReady.completed()) {
        // Keep the back buffer and mask paired until the GPU signals this submission.
        pendingFrame = frame;
        frameReady.notify();
        return;
    }
    finishFrame(frame, signal.has_value());
}

void DesktopPlayback::finishFrame(const PendingFrame& frame, bool gpuReady)
{
    if (frame.handlePickup && frame.needsRegion && maskCurrent) previousMask = mask;
    const bool maskChanged = frame.needsRegion && renderer.updateHitMask(mask, gpuReady);
    placeComposition(frame.projection, frame.unifiedFrame);
    if (settings.clickThrough) layer.present(avatar, renderer, displayedImage, settings.topmost);
    else {
        if (frame.holdRegionOpen) {
            // Let DWM composite the full alpha image while the hit region is suspended.
            if (!hitRegionSuspended && !SetWindowRgn(avatar, nullptr, FALSE))
                throw std::runtime_error("Could not suspend the hit region while dragging");
            hitRegionSuspended = true;
            hitRegionDirty = false;
        } else if (!framed && (maskChanged || hitRegionDirty || hitRegionExpanded || hitRegionSuspended)) {
            // DWM can still show the preceding frame while Windows applies this region.
            hitRegionExpanded = frame.handlePickup && maskCurrent && maskChanged && !hitRegionDirty &&
                previousMask.size() == mask.size();
            if (hitRegionExpanded) {
                for (std::size_t i = 0; i < mask.size(); ++i) previousMask[i] |= mask[i];
            }
            applyHitRegion(avatar, image, displayedImage, avatarClientSize, hitRegionExpanded ? previousMask : mask,
                hitRegionExpanded && projectionSize != canvasSize());
            hitRegionDirty = false;
            hitRegionSuspended = false;
        }
        present();
    }
    maskCurrent = frame.needsRegion;
    displayedSeated = frame.seated;
    if (speech) observeHead(*frame.scene, frame.headScene, frame.seconds);
    updateSpeechBubble(*frame.scene, frame.headScene);
    updateAgentControls(frame.seconds);
    ++movingFrames;
    const auto nowPerf = Clock::now();
    if (perfWindowStart == Clock::time_point{}) {
        perfWindowStart = nowPerf;
        perfWindowFrames = 0;
    }
    ++perfWindowFrames;
    const double perfSec = std::chrono::duration<double>(nowPerf - perfWindowStart).count();
    if (perfSec >= 0.5) {
        measuredFps = double(perfWindowFrames) / perfSec;
        avgFrameMs = measuredFps > 0.0 ? (1000.0 / measuredFps) : 0.0;
        perfWindowStart = nowPerf;
        perfWindowFrames = 0;
    }
    if (settings.showFps) fpsOverlay.framePresented(avatar, settings.clickThrough ? layer.handle() : avatar);
}

} // namespace zzz
