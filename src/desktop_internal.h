#pragma once

#include "desktop.h"
#include "chat_panel.h"
#include "desktop_layer.h"
#include "ui_window.h"
#include "voice.h"

#include <windows.h>
#include <d3d12.h>
#include <dcomp.h>
#include <dxgi1_4.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace zzz {
inline constexpr wchar_t desktopClass[] = L"ZZZDesktopPetWindow";
inline constexpr wchar_t controlClass[] = L"ZZZDesktopPetControls";
inline constexpr UINT trayMessage = WM_APP + 1;
inline constexpr UINT frameMessage = WM_APP + 2;
inline constexpr UINT frameReadyMessage = WM_APP + 3;
inline constexpr int menuHotkeyId = 1;
inline constexpr int voiceHotkeyId = 2;
inline constexpr DWORD captionedAvatarStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
inline constexpr WindowSize avatarClientSize{1040, 1216};
// Shared crop for standing, sitting and the full pickup cycle, including the tail swing on entry.
inline constexpr POINT avatarProjectionCenter{973, 593};
inline constexpr double restAfterDrag = .35;

enum class WindowPose { standing, seated, pickup };

enum MenuAction : UINT {
    exitApp = 1,
    toggleRest,
    toggleTopmost,
    toggleClickThrough,
    toggleFrame,
    openSettings,
    openChat,
    stopMotion,
    toggleFps,
    toggleClassroom,
    togglePerspective,
    toggleChatEnabled,
    toggleVoiceInput,
    toggleVoiceReply,
    wearOutfitBase = 100,
    playIdleBase = 200,
    playSeated = 250,
    playStand = 251,
};

WindowSize projectionAtScale(float scale);
RECT avatarWindowFrame(DWORD style, DWORD exStyle, UINT dpi);
UINT taskbarCreated();
WindowSize clientSize(HWND window);
void applyHitRegion(HWND window, RenderArea image, RECT displayed, WindowSize client,
    const std::vector<std::uint32_t>& mask, bool filteredHandoff);
rhi::ComPtr<rhi::ITexture> getBackBuffer(Renderer& renderer, IDXGISwapChain3* chain, UINT index, int width, int height);
Microsoft::WRL::ComPtr<IDXGISwapChain3> makeSwapChain(Renderer& renderer, IDXGIFactory2* factory, int width, int height);

class FrameTimer {
public:
    explicit FrameTimer(HWND window);
    FrameTimer(const FrameTimer&) = delete;
    FrameTimer& operator=(const FrameTimer&) = delete;
    ~FrameTimer();
    void schedule(std::chrono::steady_clock::duration delay);

private:
    HANDLE timer_;
    PTP_WAIT wait_;
};

class GpuFrameReady {
public:
    GpuFrameReady(rhi::IDevice* device, HWND window);
    GpuFrameReady(const GpuFrameReady&) = delete;
    GpuFrameReady& operator=(const GpuFrameReady&) = delete;
    ~GpuFrameReady();

    FrameSignal nextSignal() { return {fence_.get(), ++value_}; }
    bool completed() const { return native_->GetCompletedValue() >= value_; }
    void notify();
    void wait() const;

private:
    rhi::IDevice* device_;
    rhi::ComPtr<rhi::IFence> fence_;
    ID3D12Fence* native_;
    HANDLE event_;
    PTP_WAIT wait_;
    std::uint64_t value_ = 0;
};

struct HeadPat {
    struct Point { float x, y; };
    std::optional<Point> previous;
    Point previousMotion{};
    double expires = 0;
    float angle = 0, distance = 0;
    unsigned reversals = 0;
    bool latched = false;

    bool sample(std::optional<Point> cursor, float radius, double seconds);
};

struct SmokeProfile {
    std::filesystem::path directory;
    explicit SmokeProfile(bool enabled);
    ~SmokeProfile();
};

struct DesktopPlayback {
    using Clock = std::chrono::steady_clock;

    struct DesktopScene {
        Scene scene;
        std::size_t gpuIndex;
    };

    struct PendingFrame {
        const DesktopScene* scene;
        const Scene* headScene;
        WindowSize projection;
        double seconds;
        bool seated, handlePickup, needsRegion, holdRegionOpen, classroomBackground, unifiedFrame;
    };

    struct PointerDrag {
        POINT start, last, origin;
    };

    const CharacterSpec& character;
    Renderer& renderer;
    IDXGIFactory2* factory;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain;
    IDCompositionDevice* composition;
    IDCompositionVisual* root, *visual;
    Microsoft::WRL::ComPtr<IDCompositionVisual> backdrop;
    const std::filesystem::path& assets;
    const std::filesystem::path& standingAssets;
    const std::filesystem::path& classroomAssets;
    const ProfilePaths& profile;
    DesktopSettings settings;
    std::optional<VoiceReactions> speech;
    std::optional<ChatPanel> chat;
    HeadPat headPat;
    ClickThroughLayer layer;
    FpsOverlay fpsOverlay;
    SpeechBubbleOverlay speechBubble;
    HWND avatar, controls = nullptr, settingsDialog = nullptr;
    UiWindow settingsUi;
    DesktopSettings settingsDraft;
    ChatProviderSettings providerSaved;
    ChatProviderSettings providerDraft;
    std::vector<AgentModelOption> dshModelCatalog;
    std::vector<AgentModelOption> codexModelCatalog;
    bool providerCustomModel = false;
    std::string settingsError;
    VoiceConfigSnapshot voiceDraft;
    bool voiceDraftLoaded = false;
    bool voiceDraftDirty = false;
    int voiceTriggerIndex = 0;
    std::string voiceSearch;
    bool voiceOnlySelected = false;
    std::string voiceStatus;
    enum class Shortcut { none, menu, voice };
    Shortcut shortcutCapture = Shortcut::none;
    FrameTimer frameTimer;
    GpuFrameReady frameReady;
    std::optional<PendingFrame> pendingFrame;
    NOTIFYICONDATAW tray{};
    HICON trayIconOwned = nullptr;
    bool trayReady = false, hotkeyRegistered = false, voiceHotkeyRegistered = false;
    bool menuOpen = false, framed = false, hitRegionDirty = false;
    bool hitRegionExpanded = false, hitRegionSuspended = false;
    bool maskCurrent = false;
    bool compositionDirty = false;
    bool composedClassroomBg = false;
    bool composedPerspective = true;
    std::vector<std::optional<DesktopScene>> scenes;
    std::vector<std::optional<DesktopScene>> unifiedScenes;
    double seatTransition = 0;
    std::optional<double> lastSeatSeconds;
    std::array<rhi::ComPtr<rhi::ITexture>, 2> backBuffers;
    RenderArea image;
    std::optional<RenderArea> seatedReference;
    RECT displayedImage{};
    WindowSize projectionSize{0, 0};
    POINT windowOffset{};
    std::optional<WindowPose> windowPose;
    std::size_t outfit = 0, composedOutfit = 0;
    bool requestedSeated, displayedSeated;
    bool manualRestLocked = false;
    double autoIdleOffset = 0.0;
    std::optional<ManualIdle> manualIdle;
    PickupMotion pickup;
    std::optional<PointerDrag> pointerDrag;
    bool movingAvatar = false;
    double resumeAt = 0;
    std::vector<std::uint32_t> mask, previousMask;
    Clock::time_point started = Clock::now();
    Clock::time_point lastFrame;
    std::exception_ptr failure;
    unsigned movingFrames = 0;

    DesktopPlayback(const CharacterSpec& character, Renderer& renderer, Scene scene, IDXGIFactory2* factory,
        IDCompositionDevice* composition, IDCompositionVisual* root, IDCompositionVisual* visual, HWND avatar,
        const std::filesystem::path& assets, const std::filesystem::path& standingAssets,
        const std::filesystem::path& classroomAssets, const ProfilePaths& profile, DesktopSettings initialSettings,
        bool seated, bool startInClassroom);
    ~DesktopPlayback();

    void addTrayIcon();
    void unregisterHotkeys();
    void registerHotkeys();
    bool hasUnifiedSeat() const;
    bool canStand() const { return hasUnifiedSeat() || !standingAssets.empty(); }
    bool canClassroom() const { return hasUnifiedSeat(); }
    bool voiceInputActive() const { return settings.chatEnabled && settings.voiceInputEnabled; }
    bool voiceReplyActive() const { return settings.chatEnabled && settings.voiceReplyEnabled; }
    double elapsed() const { return std::chrono::duration<double>(Clock::now() - started).count(); }
    Clock::duration frameInterval() const;
    void startFrames();
    void tickFrame();
    void finishPendingFrame(bool wait);
    std::size_t sceneIndex(std::size_t selected, bool seated) const { return selected * 2 + std::size_t(seated); }
    std::size_t alternateOutfit() const;
    DesktopScene& loadVrmScene(std::size_t selected, bool seated);
    DesktopScene& getVrmStandingScene();
    DesktopScene& loadUnifiedScene(std::size_t selected);
    DesktopScene& getUnifiedScene();
    DesktopScene& getScene(bool seated);
    void setClassroomBackground(bool enabled);
    void setAvatarPerspective(bool enabled);
    void setChatFeatures(bool chatEnabled, bool voiceInputEnabled, bool voiceReplyEnabled);
    void zoom(int delta, POINT cursor);
    void setTopmost();
    void placeFpsOverlay();
    void setClickThrough(bool enabled);
    void createBackdrop();
    void sizeBackdrop(WindowSize size);
    void changeFrame();
    void showSettings();
    void closeSettings();
    void drawSettings();
    void applySettings();
    void wear(std::size_t next, bool preserveDialogue = false);
    std::string currentPoseLabel() const;
    void executeChatAction(const PetAction& action);
    void select(UINT action, bool fromTray = false);
    void menu(std::optional<POINT> position = std::nullopt, bool fromTray = false);
    void replaceSwapChain(int imageWidth, int imageHeight);
    WindowSize canvasSize() const { return {renderer.canvasWidth(), renderer.canvasHeight()}; }
    POINT canvasToClient(int x, int y) const;
    WindowSize projectionForScale(float scale) const;
    WindowSize prepareComposition(const DesktopScene& active, WindowPose pose, bool classroomBackground);
    void placeComposition(WindowSize next, bool classroomBackground, bool unifiedFrame);
    void present();
    void beginMovement(double seconds);
    void finishMovement(double seconds);
    bool startPointerDrag(POINT cursor);
    void dragPointerTo(POINT cursor);
    void endPointerDrag(bool cancel = false);
    void observeHead(const DesktopScene& active, const Scene* headScene, double seconds, bool classroomBackground);
    void updateSpeechBubble(const DesktopScene& active, const Scene* headScene, bool classroomBackground);
    void move(HWND window, double seconds, bool deferReadback = false);
    void finishFrame(const PendingFrame& frame, bool gpuReady);
};

// Desktop smoke checks (implemented in desktop_smoke.cpp)
void checkAnimatedHitRegion(HWND window, DesktopPlayback& playback);
void checkDesktop(const DesktopPlayback& playback);
void checkAnimationTimer(const DesktopPlayback& playback);
void checkStateSwitches(HWND window, DesktopPlayback& playback);
void checkLockedPixels(const DesktopPlayback& playback);
void checkPanelDrag(DesktopPlayback& playback);
void checkPanelFollow(DesktopPlayback& playback);
void checkControls(HWND window, DesktopPlayback& playback);
void checkEventVoices(DesktopPlayback& playback, const std::filesystem::path& library);
void checkClassroom(HWND window, DesktopPlayback& playback);

} // namespace zzz
