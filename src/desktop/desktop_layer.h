#pragma once

#include "render/renderer.h"

#include <windows.h>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace zzz {
class ClickThroughLayer {
public:
    ClickThroughLayer() = default;
    ~ClickThroughLayer();
    ClickThroughLayer(const ClickThroughLayer&) = delete;
    ClickThroughLayer& operator=(const ClickThroughLayer&) = delete;

    void present(HWND avatar, const Renderer& renderer, RECT displayedImage, bool topmost);
    void hide() const;
    HWND handle() const { return window_; }

private:
    HWND window_ = nullptr;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ original_ = nullptr;
    std::uint8_t* pixels_ = nullptr;
    SIZE size_{};
};

class FpsOverlay {
public:
    FpsOverlay() = default;
    ~FpsOverlay();
    FpsOverlay(const FpsOverlay&) = delete;
    FpsOverlay& operator=(const FpsOverlay&) = delete;

    void place(HWND anchor, HWND owner);
    void framePresented(HWND anchor, HWND owner);
    void hide();
    HWND handle() const { return window_; }

private:
    using Clock = std::chrono::steady_clock;
    HWND window_ = nullptr, owner_ = nullptr;
    HFONT font_ = nullptr;
    RECT position_{};
    UINT dpi_ = 0;
    Clock::time_point intervalStart_;
    unsigned frameCount_ = 0;
    int fps_ = -1;
};

class SpeechBubbleOverlay {
public:
    SpeechBubbleOverlay() = default;
    ~SpeechBubbleOverlay();
    SpeechBubbleOverlay(const SpeechBubbleOverlay&) = delete;
    SpeechBubbleOverlay& operator=(const SpeechBubbleOverlay&) = delete;

    void update(HWND anchor, HWND owner, POINT headScreen, int headRadiusPx,
        std::wstring_view speakerName, std::wstring_view text, std::uint64_t revision,
        float alpha, bool topmost);
    void hide();
    HWND handle() const { return window_; }

private:
    void ensureGdiplus();
    void renderBitmap(UINT dpi, std::wstring_view speakerName, std::wstring_view text, int tailOffsetX, bool showTail);

    HWND window_ = nullptr, owner_ = nullptr;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ original_ = nullptr;
    SIZE size_{};
    UINT dpi_ = 0;
    std::uint64_t renderedRevision_ = 0;
    int renderedTailOffset_ = -9999;
    bool renderedShowTail_ = false;
    std::wstring renderedText_;
    ULONG_PTR gdipToken_ = 0;
    bool gdipStarted_ = false;
    POINT lastPos_{-99999, -99999};
    BYTE lastAlpha_ = 0;
};
}
