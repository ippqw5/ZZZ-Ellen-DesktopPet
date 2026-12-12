#include "desktop_layer.h"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <stdexcept>

namespace zzz {
namespace {
constexpr wchar_t fpsClass[] = L"ZZZDesktopPetFps";
constexpr wchar_t initialFpsLabel[] = L"— FPS";

LRESULT CALLBACK fpsWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        RECT textArea{};
        GetClientRect(window, &textArea);
        FillRect(dc, &textArea, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        const auto font = reinterpret_cast<HFONT>(GetWindowLongPtrW(window, GWLP_USERDATA));
        const auto old = font ? SelectObject(dc, font) : nullptr;
        SetBkMode(dc, TRANSPARENT);
        wchar_t label[24]{};
        GetWindowTextW(window, label, int(std::size(label)));
        constexpr UINT style = DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX;
        textArea.right -= 3;
        auto shadow = textArea;
        OffsetRect(&shadow, 1, 1);
        SetTextColor(dc, RGB(14, 23, 16));
        DrawTextW(dc, label, -1, &shadow, style);
        SetTextColor(dc, RGB(74, 240, 106));
        DrawTextW(dc, label, -1, &textArea, style);
        if (old) SelectObject(dc, old);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}

ClickThroughLayer::~ClickThroughLayer()
{
    if (window_) DestroyWindow(window_);
    if (bitmap_) {
        SelectObject(dc_, original_);
        DeleteObject(bitmap_);
    }
    if (dc_) DeleteDC(dc_);
}

void ClickThroughLayer::present(HWND avatar, const Renderer& renderer, RECT content, bool topmost)
{
    RECT client{};
    GetClientRect(avatar, &client);
    POINT origin{};
    ClientToScreen(avatar, &origin);
    OffsetRect(&client, origin.x, origin.y);
    OffsetRect(&content, origin.x, origin.y);
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const RECT desktop{x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    RECT visible{};
    if (!IntersectRect(&visible, &content, &client) || !IntersectRect(&visible, &visible, &desktop)) {
        hide();
        return;
    }
    SIZE size{visible.right - visible.left, visible.bottom - visible.top};
    if (!window_) {
        // Layered hit testing passes through to other processes even at opaque pixels.
        window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            L"STATIC", L"ZZZ-Ellen-DesktopPet", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window_) throw std::runtime_error("Could not create the click-through layer");
    }
    if (!dc_) {
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) throw std::runtime_error("Could not create the click-through surface context");
    }
    if (size.cx != size_.cx || size.cy != size_.cy) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size.cx;
        info.bmiHeader.biHeight = -size.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        const auto bitmap = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap) throw std::runtime_error("Could not allocate the click-through bitmap");
        const auto last = SelectObject(dc_, bitmap);
        if (bitmap_) DeleteObject(bitmap_);
        else original_ = last;
        bitmap_ = bitmap;
        pixels_ = static_cast<std::uint8_t*>(pixels);
        size_ = size;
    }
    renderer.copyPremultiplied(pixels_, size.cx, size.cy, visible.left - content.left, visible.top - content.top,
        content.right - content.left, content.bottom - content.top);
    POINT position{visible.left, visible.top}, source{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(window_, nullptr, &position, &size, dc_, &source, 0, &blend, ULW_ALPHA))
        throw std::runtime_error("Could not present the click-through layer");
    const bool isTopmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (topmost != isTopmost)
        SetWindowPos(window_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (!IsWindowVisible(window_)) ShowWindow(window_, SW_SHOWNOACTIVATE);
}

void ClickThroughLayer::hide() const
{
    if (window_) ShowWindow(window_, SW_HIDE);
}

FpsOverlay::~FpsOverlay()
{
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
}

void FpsOverlay::place(HWND anchor, HWND owner)
{
    RECT client{};
    POINT origin{};
    if (!owner || !IsWindowVisible(owner) || IsIconic(anchor) ||
        !GetClientRect(anchor, &client) || !ClientToScreen(anchor, &origin)) {
        hide();
        return;
    }
    if (!window_) {
        const auto module = GetModuleHandleW(nullptr);
        WNDCLASSW klass{};
        klass.hInstance = module;
        klass.lpfnWndProc = fpsWindowProc;
        klass.lpszClassName = fpsClass;
        if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Could not register the FPS overlay");
        window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            fpsClass, initialFpsLabel, WS_POPUP, 0, 0, 0, 0, owner, nullptr, module, nullptr);
        if (!window_ || !SetLayeredWindowAttributes(window_, RGB(0, 0, 0), 0, LWA_COLORKEY))
            throw std::runtime_error("Could not create the FPS overlay");
        owner_ = owner;
    }
    if (owner_ != owner) {
        SetWindowLongPtrW(window_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
        owner_ = owner;
    }

    const auto dpi = GetDpiForWindow(anchor);
    const auto scaled = [dpi](int pixels) { return MulDiv(pixels, dpi, 96); };
    if (dpi_ != dpi) {
        const auto font = CreateFontW(-scaled(16), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        if (!font) throw std::runtime_error("Could not create the FPS overlay font");
        SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(font));
        if (font_) DeleteObject(font_);
        font_ = font;
        dpi_ = dpi;
        InvalidateRect(window_, nullptr, FALSE);
    }
    const LONG width = scaled(92), height = scaled(26);
    const LONG right = origin.x + client.right - scaled(8), top = origin.y + scaled(7);
    const RECT next{right - width, top, right, top + height};
    const bool above = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    const bool isTopmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (above != isTopmost || !EqualRect(&next, &position_) || !IsWindowVisible(window_)) {
        const auto flags = SWP_NOACTIVATE | SWP_SHOWWINDOW | (above == isTopmost ? SWP_NOZORDER : 0);
        if (!SetWindowPos(window_, above ? HWND_TOPMOST : HWND_NOTOPMOST, next.left, next.top, width, height, flags))
            throw std::runtime_error("Could not position the FPS overlay");
        position_ = next;
    }
}

void FpsOverlay::framePresented(HWND anchor, HWND owner)
{
    place(anchor, owner);
    if (!window_ || !IsWindowVisible(window_)) return;
    const auto now = Clock::now();
    if (intervalStart_ == Clock::time_point{}) {
        intervalStart_ = now;
        return;
    }
    ++frameCount_;
    const auto interval = std::chrono::duration<double>(now - intervalStart_).count();
    if (interval < .5) return;
    const auto measured = int(std::lround(frameCount_ / interval));
    frameCount_ = 0;
    intervalStart_ = now;
    if (measured == fps_) return;
    fps_ = measured;
    wchar_t label[24]{};
    std::swprintf(label, std::size(label), L"%d FPS", fps_);
    SetWindowTextW(window_, label);
    InvalidateRect(window_, nullptr, FALSE);
}

void FpsOverlay::hide()
{
    if (window_ && IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
    if (window_ && fps_ >= 0) {
        SetWindowTextW(window_, initialFpsLabel);
        InvalidateRect(window_, nullptr, FALSE);
    }
    fps_ = -1;
    intervalStart_ = {};
    frameCount_ = 0;
}

namespace {
constexpr wchar_t bubbleClass[] = L"ZZZDesktopPetBubble";

LRESULT CALLBACK bubbleWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(window, message, wparam, lparam);
}

void buildBubblePath(Gdiplus::GraphicsPath& path, Gdiplus::RectF box, float radius,
    bool showTail, float tailTipX, float tailWidth, float tailHeight)
{
    const float r = std::min({radius, box.Width * .5f, box.Height * .5f});
    const float d = r * 2.f;
    const float left = box.X;
    const float top = box.Y;
    const float right = box.X + box.Width;
    const float bottom = box.Y + box.Height;

    path.StartFigure();
    // Top-left corner
    path.AddArc(left, top, d, d, 180.f, 90.f);
    // Top-right corner
    path.AddArc(right - d, top, d, d, 270.f, 90.f);
    // Bottom-right corner
    path.AddArc(right - d, bottom - d, d, d, 0.f, 90.f);
    if (showTail) {
        const float halfW = tailWidth * .5f;
        const float minTip = left + r + halfW + 4.f;
        const float maxTip = right - r - halfW - 4.f;
        const float clampedTip = std::clamp(tailTipX, minTip, std::max(minTip, maxTip));
        path.AddLine(clampedTip + halfW, bottom, clampedTip, bottom + tailHeight);
        path.AddLine(clampedTip, bottom + tailHeight, clampedTip - halfW, bottom);
    }
    // Bottom-left corner
    path.AddArc(left, bottom - d, d, d, 90.f, 90.f);
    path.CloseFigure();
}
} // namespace

SpeechBubbleOverlay::~SpeechBubbleOverlay()
{
    if (window_) DestroyWindow(window_);
    if (bitmap_) {
        SelectObject(dc_, original_);
        DeleteObject(bitmap_);
    }
    if (dc_) DeleteDC(dc_);
    if (gdipStarted_) Gdiplus::GdiplusShutdown(gdipToken_);
}

void SpeechBubbleOverlay::ensureGdiplus()
{
    if (gdipStarted_) return;
    Gdiplus::GdiplusStartupInput input{};
    if (Gdiplus::GdiplusStartup(&gdipToken_, &input, nullptr) != Gdiplus::Ok)
        throw std::runtime_error("Could not initialize GDI+ for speech bubble");
    gdipStarted_ = true;
}

void SpeechBubbleOverlay::renderBitmap(UINT dpi, std::wstring_view speakerName, std::wstring_view text,
    int tailOffsetX, bool showTail)
{
    ensureGdiplus();
    const float s = dpi ? float(dpi) / 96.f : 1.f;
    const float padX = 14.f * s;
    const float padY = 10.f * s;
    const float shadowPad = 8.f * s;
    const float tailH = showTail ? 10.f * s : 0.f;
    const float tailW = 16.f * s;
    const float cornerR = 12.f * s;
    const float maxTextW = 280.f * s;
    const float minBoxW = 108.f * s;
    const float maxTextH = 190.f * s;

    Gdiplus::FontFamily family(L"Microsoft YaHei UI");
    Gdiplus::FontFamily fallback(L"Segoe UI");
    const Gdiplus::FontFamily* activeFamily = family.IsAvailable() ? &family : &fallback;
    Gdiplus::Font nameFont(activeFamily, 10.f * s, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font bodyFont(activeFamily, 13.5f * s, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetFormatFlags(fmt.GetFormatFlags() & ~Gdiplus::StringFormatFlagsNoWrap);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);

    // Measure text using a scratch 1x1 graphics context
    Gdiplus::Bitmap scratch(1, 1, PixelFormat32bppPARGB);
    Gdiplus::Graphics measureG(&scratch);
    measureG.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    Gdiplus::RectF nameBounds{};
    if (!speakerName.empty()) {
        measureG.MeasureString(speakerName.data(), int(speakerName.size()), &nameFont,
            Gdiplus::RectF(0, 0, maxTextW, 40.f * s), &fmt, &nameBounds);
    }
    Gdiplus::RectF bodyBounds{};
    measureG.MeasureString(text.data(), int(text.size()), &bodyFont,
        Gdiplus::RectF(0, 0, maxTextW, maxTextH), &fmt, &bodyBounds);

    const float headerGap = speakerName.empty() ? 0.f : 4.f * s;
    const float contentW = std::max(nameBounds.Width, bodyBounds.Width) + 2.f * s;
    const float contentH = (speakerName.empty() ? 0.f : nameBounds.Height + headerGap) +
        std::min(bodyBounds.Height + 2.f * s, maxTextH);

    const float boxW = std::max(minBoxW, std::ceil(contentW + padX * 2.f));
    const float boxH = std::ceil(contentH + padY * 2.f);
    const int bmpW = int(std::ceil(boxW + shadowPad * 2.f));
    const int bmpH = int(std::ceil(boxH + tailH + shadowPad * 2.f + 2.f * s));

    if (!dc_) {
        dc_ = CreateCompatibleDC(nullptr);
        if (!dc_) throw std::runtime_error("Could not create speech bubble DC");
    }
    void* rawPixels = nullptr;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bmpW;
    info.bmiHeader.biHeight = -bmpH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HBITMAP nextBmp = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &rawPixels, nullptr, 0);
    if (!nextBmp || !rawPixels) throw std::runtime_error("Could not allocate speech bubble bitmap");
    std::memset(rawPixels, 0, std::size_t(bmpW) * std::size_t(bmpH) * 4u);

    {
        Gdiplus::Bitmap canvas(bmpW, bmpH, bmpW * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(rawPixels));
        Gdiplus::Graphics g(&canvas);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

        const Gdiplus::RectF box(shadowPad, shadowPad, boxW, boxH);
        const float tailTipX = box.X + box.Width * .5f + float(tailOffsetX);

        // Soft layered drop shadow
        for (int pass = 3; pass >= 1; --pass) {
            const float spread = float(pass) * 1.4f * s;
            const Gdiplus::RectF shBox(box.X - spread * .4f, box.Y + float(pass) * 1.2f * s,
                box.Width + spread * .8f, box.Height + spread * .3f);
            Gdiplus::GraphicsPath shPath;
            buildBubblePath(shPath, shBox, cornerR + spread * .3f, showTail, tailTipX, tailW, tailH);
            Gdiplus::SolidBrush shBrush(Gdiplus::Color(BYTE(26 - pass * 5), 6, 8, 14));
            g.FillPath(&shBrush, &shPath);
        }

        // Main bubble fill + pink-tinted accent border matching Ellen's UI palette
        Gdiplus::GraphicsPath bubblePath;
        buildBubblePath(bubblePath, box, cornerR, showTail, tailTipX, tailW, tailH);
        Gdiplus::SolidBrush fillBrush(Gdiplus::Color(238, 22, 27, 42));
        g.FillPath(&fillBrush, &bubblePath);
        Gdiplus::Pen borderPen(Gdiplus::Color(225, 244, 166, 190), std::max(1.25f, 1.5f * s));
        borderPen.SetLineJoin(Gdiplus::LineJoinRound);
        g.DrawPath(&borderPen, &bubblePath);

        float textY = box.Y + padY;
        if (!speakerName.empty()) {
            Gdiplus::SolidBrush nameBrush(Gdiplus::Color(255, 248, 174, 196));
            Gdiplus::RectF nr(box.X + padX, textY, box.Width - padX * 2.f, nameBounds.Height + 4.f * s);
            g.DrawString(speakerName.data(), int(speakerName.size()), &nameFont, nr, &fmt, &nameBrush);
            textY += nameBounds.Height + headerGap;
        }
        Gdiplus::SolidBrush bodyBrush(Gdiplus::Color(255, 242, 245, 252));
        Gdiplus::RectF br(box.X + padX, textY, box.Width - padX * 2.f, box.Y + box.Height - padY - textY + 2.f * s);
        g.DrawString(text.data(), int(text.size()), &bodyFont, br, &fmt, &bodyBrush);
    }

    const auto prev = SelectObject(dc_, nextBmp);
    if (bitmap_) DeleteObject(bitmap_);
    else original_ = prev;
    bitmap_ = nextBmp;
    size_ = {bmpW, bmpH};
    dpi_ = dpi;
    renderedTailOffset_ = tailOffsetX;
    renderedShowTail_ = showTail;
    renderedText_.assign(text);
}

void SpeechBubbleOverlay::update(HWND anchor, HWND owner, POINT headScreen, int headRadiusPx,
    std::wstring_view speakerName, std::wstring_view text, std::uint64_t revision,
    float alpha, bool topmost)
{
    if (!owner || !IsWindowVisible(owner) || IsIconic(anchor) || text.empty() || alpha <= .01f) {
        hide();
        return;
    }
    if (!window_) {
        const auto module = GetModuleHandleW(nullptr);
        WNDCLASSW klass{};
        klass.hInstance = module;
        klass.lpfnWndProc = bubbleWindowProc;
        klass.lpszClassName = bubbleClass;
        if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Could not register the speech bubble window");
        window_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            bubbleClass, L"", WS_POPUP, 0, 0, 0, 0, owner, nullptr, module, nullptr);
        if (!window_) throw std::runtime_error("Could not create the speech bubble window");
        owner_ = owner;
    }
    if (owner_ != owner) {
        SetWindowLongPtrW(window_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
        owner_ = owner;
    }

    const UINT dpi = GetDpiForWindow(anchor);
    const int gap = MulDiv(10, dpi ? int(dpi) : 96, 96);
    const int shadowPad = MulDiv(8, dpi ? int(dpi) : 96, 96);

    // Ensure initial size is known for layout calculation
    const bool textChanged = revision != renderedRevision_ || dpi != dpi_ || text != renderedText_ || !bitmap_;
    if (textChanged) {
        renderBitmap(dpi, speakerName, text, 0, true);
        renderedRevision_ = revision;
    }

    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(headScreen, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT& work = monitor.rcWork;

    int targetX = headScreen.x - size_.cx / 2;
    int targetY = headScreen.y - headRadiusPx - gap - size_.cy + shadowPad;
    bool showTail = true;

    // If Ellen's head is near the very top of the monitor, place bubble cleanly beside her head
    if (targetY < work.top) {
        showTail = false;
        const int rightSpace = work.right - (headScreen.x + headRadiusPx + gap);
        const int leftSpace = (headScreen.x - headRadiusPx - gap) - work.left;
        if (rightSpace >= size_.cx || rightSpace >= leftSpace) {
            targetX = headScreen.x + headRadiusPx + gap;
        } else {
            targetX = headScreen.x - headRadiusPx - gap - size_.cx;
        }
        targetY = std::clamp<int>(int(headScreen.y) - int(size_.cy) / 2, int(work.top), std::max(int(work.top), int(work.bottom - size_.cy)));
    }

    targetX = std::clamp<int>(targetX, int(work.left), std::max(int(work.left), int(work.right - size_.cx)));
    targetY = std::clamp<int>(targetY, int(work.top), std::max(int(work.top), int(work.bottom - size_.cy)));

    const int tailOffsetX = showTail ? (int(headScreen.x) - (targetX + int(size_.cx) / 2)) : 0;
    const bool tailChanged = showTail != renderedShowTail_ || std::abs(tailOffsetX - renderedTailOffset_) >= 4;
    if (tailChanged) {
        renderBitmap(dpi, speakerName, text, tailOffsetX, showTail);
        // Re-anchor bottom cleanly in case showTail toggled height
        if (showTail) {
            targetY = std::clamp<int>(int(headScreen.y) - headRadiusPx - gap - int(size_.cy) + shadowPad,
                int(work.top), std::max(int(work.top), int(work.bottom - size_.cy)));
        }
    }

    const BYTE byteAlpha = BYTE(std::clamp(int(std::lround(alpha * 255.f)), 0, 255));
    const POINT pos{targetX, targetY};
    const bool wasVisible = IsWindowVisible(window_) != FALSE;
    if (textChanged || tailChanged || pos.x != lastPos_.x || pos.y != lastPos_.y || byteAlpha != lastAlpha_ || !wasVisible) {
        POINT src{0, 0};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, byteAlpha, AC_SRC_ALPHA};
        UpdateLayeredWindow(window_, nullptr, const_cast<POINT*>(&pos), &size_, dc_, &src, 0, &blend, ULW_ALPHA);
        lastPos_ = pos;
        lastAlpha_ = byteAlpha;
    }
    const bool isTopmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (topmost != isTopmost || !wasVisible) {
        SetWindowPos(window_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

void SpeechBubbleOverlay::hide()
{
    if (window_ && IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
    lastAlpha_ = 0;
}
}
