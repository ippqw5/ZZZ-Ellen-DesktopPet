#pragma once

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <chrono>
#include <functional>
#include <optional>

struct ImGuiContext;

namespace zzz {
class UiWindow {
public:
    UiWindow() = default;
    ~UiWindow();
    UiWindow(const UiWindow&) = delete;
    UiWindow& operator=(const UiWindow&) = delete;

    void create(HWND owner, const wchar_t* title, SIZE size, SIZE minimum, std::optional<RECT> otherPanel = {});
    void createOverlay(HWND owner, SIZE size);
    void restoreSize(SIZE size);
    void placeOverlay(POINT position, SIZE size, bool topmost);
    void placeBelowOwner(SIZE size, bool topmost, std::uint64_t layoutKey = 0, bool freezeAnchor = false);
    void show() const;
    void showOverlay(bool activate = false) const;
    void hide();
    void draw(const std::function<void()>& content, std::optional<RECT> otherPanel = {});
    std::optional<RECT> destination() const;
    bool visible() const;
    bool takeCloseRequest();
    bool takeUserResize();
    bool takeDeactivated();
    HWND handle() const { return window_; }
    float scale() const { return scale_; }

private:
    using Clock = std::chrono::steady_clock;
    struct Motion {
        POINT start, end;
        Clock::time_point started;
    };

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM value, LPARAM data);
    void applyDpi();
    void destroy();
    void followOwner(const std::optional<RECT>& otherPanel);

    HWND window_ = nullptr;
    ImGuiContext* context_ = nullptr;
    SIZE minimum_{};
    float scale_ = 1;
    bool win32Ready_ = false, rendererReady_ = false, closeRequested_ = false, userResized_ = false;
    bool resizePending_ = true, userMoving_ = false, overlay_ = false, deactivated_ = false;
    struct DockAnchor {
        LONG centerX = 0;
        LONG bottomY = 0;
        std::uint64_t layoutKey = 0;
    };
    RECT lastOverlayRect_{};
    bool lastOverlayTopmost_ = false;
    std::optional<DockAnchor> dockAnchor_;
    std::optional<POINT> lastOwnerPosition_;
    std::optional<Motion> motion_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> deviceContext_;
    Microsoft::WRL::ComPtr<IDXGISwapChain> swapChain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> compDevice_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> compTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> compVisual_;
};

// A visually prominent action within a panel.
bool primaryButton(const char* label, float width = 0);
}
