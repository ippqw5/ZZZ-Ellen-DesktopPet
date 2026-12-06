#include "ui_window.h"
#include "resource.h"

#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>
#include <dwmapi.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <tuple>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace zzz {
namespace {
constexpr wchar_t panelClass[] = L"ZZZDesktopPetPanel";
constexpr ImVec4 ink{.055f, .066f, .098f, 1};

RECT avatarBounds(HWND window)
{
    RECT rect{}, region{};
    GetWindowRect(window, &rect);
    if (GetWindowRgnBox(window, &region) < SIMPLEREGION) return rect;
    OffsetRect(&region, rect.left, rect.top);
    return region;
}

long long overlapArea(const RECT& first, const RECT& second)
{
    RECT overlap{};
    if (!IntersectRect(&overlap, &first, &second)) return 0;
    return 1LL * (overlap.right - overlap.left) * (overlap.bottom - overlap.top);
}

constexpr LONG panelGap = 12;

POINT panelPosition(RECT avatar, const RECT& work, SIZE size, POINT preferred, std::optional<RECT> otherPanel = {})
{
    InflateRect(&avatar, panelGap, panelGap);
    if (otherPanel) InflateRect(&*otherPanel, panelGap, panelGap);
    const auto right = std::max(work.left, work.right - size.cx);
    const auto bottom = std::max(work.top, work.bottom - size.cy);
    const auto clamp = [&](POINT position) -> POINT {
        return {std::clamp(position.x, work.left, right), std::clamp(position.y, work.top, bottom)};
    };
    preferred = clamp(preferred);
    const auto score = [&](POINT position) {
        const RECT panel{position.x, position.y, position.x + size.cx, position.y + size.cy};
        const auto dx = 1LL * position.x - preferred.x, dy = 1LL * position.y - preferred.y;
        return std::tuple{overlapArea(panel, avatar), otherPanel ? overlapArea(panel, *otherPanel) : 0,
            dx * dx + dy * dy};
    };
    POINT best = preferred;
    auto bestScore = score(best);
    if (std::get<0>(bestScore) == 0 && std::get<1>(bestScore) == 0) return best;
    const auto consider = [&](POINT candidate) {
        candidate = clamp(candidate);
        if (const auto rank = score(candidate); rank < bestScore) {
            best = candidate;
            bestScore = rank;
        }
    };
    const auto xs = {preferred.x, work.left, right, avatar.left - size.cx, avatar.right,
        otherPanel ? otherPanel->left - size.cx : preferred.x, otherPanel ? otherPanel->right : preferred.x};
    const auto ys = {preferred.y, work.top, bottom, avatar.top - size.cy, avatar.bottom,
        otherPanel ? otherPanel->top - size.cy : preferred.y, otherPanel ? otherPanel->bottom : preferred.y};
    for (const auto x : xs)
        for (const auto y : ys) consider({x, y});
    return best;
}

LONG bezierCoordinate(LONG start, LONG end, double t, double firstControl)
{
    const double u = 1 - t;
    return std::lround(u * u * u * start + 3 * u * u * t * std::lerp(double(start), double(end), firstControl) +
        (3 * u * t * t + t * t * t) * end);
}

struct CurrentContext {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    explicit CurrentContext(ImGuiContext* context) { ImGui::SetCurrentContext(context); }
    ~CurrentContext() { ImGui::SetCurrentContext(previous); }
};
}

bool primaryButton(const char* label, float width)
{
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 9.f);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, .97f, .98f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.88f, .27f, .44f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.95f, .35f, .52f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.76f, .20f, .37f, 1.f));
    const bool pressed = ImGui::Button(label, {width, 0});
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    return pressed;
}

UiWindow::~UiWindow()
{
    destroy();
}

void UiWindow::destroy()
{
    if (context_) {
        ImGuiContext* previous = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(context_);
        if (rendererReady_) ImGui_ImplDX11_Shutdown();
        if (win32Ready_) ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(context_);
        if (previous != context_) ImGui::SetCurrentContext(previous);
        context_ = nullptr;
    }
    rendererReady_ = win32Ready_ = false;
    if (window_) DestroyWindow(window_);
    compVisual_.Reset();
    compTarget_.Reset();
    compDevice_.Reset();
    target_.Reset();
    swapChain_.Reset();
    deviceContext_.Reset();
    device_.Reset();
    resizePending_ = true;
    userMoving_ = false;
    overlay_ = false;
    lastOverlayRect_ = {};
    lastOverlayTopmost_ = false;
    lastOwnerPosition_.reset();
    motion_.reset();
}

void UiWindow::createOverlay(HWND owner, SIZE size)
{
    if (window_) return;
    destroy();
    overlay_ = true;
    WNDCLASSW klass{};
    klass.hInstance = GetModuleHandleW(nullptr);
    klass.lpszClassName = panelClass;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hIcon = LoadIconW(klass.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    klass.lpfnWndProc = procedure;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw std::runtime_error("Could not register the ImGui overlay window");

    minimum_ = size;
    const auto dpi = GetDpiForWindow(owner);
    scale_ = dpi ? dpi / 96.f : 1;
    const LONG pxW = std::max<LONG>(64, LONG(std::lround(size.cx * scale_)));
    const LONG pxH = std::max<LONG>(34, LONG(std::lround(size.cy * scale_)));
    if (!CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW, panelClass, L"", WS_POPUP,
            0, 0, pxW, pxH, owner, nullptr, klass.hInstance, this))
        throw std::runtime_error("Could not open the ImGui overlay window");

    try {
        auto createDevice = [&](D3D_DRIVER_TYPE driver) {
            return D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, device_.ReleaseAndGetAddressOf(), nullptr,
                deviceContext_.ReleaseAndGetAddressOf());
        };
        if (FAILED(createDevice(D3D_DRIVER_TYPE_HARDWARE)) && FAILED(createDevice(D3D_DRIVER_TYPE_WARP)))
            throw std::runtime_error("Could not initialize the ImGui overlay D3D11 device");

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
        if (FAILED(device_.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
            throw std::runtime_error("Could not acquire DXGI factory for overlay");

        DXGI_SWAP_CHAIN_DESC1 swapDesc{};
        swapDesc.Width = UINT(pxW);
        swapDesc.Height = UINT(pxH);
        swapDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        swapDesc.SampleDesc.Count = 1;
        swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swapDesc.BufferCount = 2;
        swapDesc.Scaling = DXGI_SCALING_STRETCH;
        swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        swapDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        Microsoft::WRL::ComPtr<IDXGISwapChain1> compSwap;
        if (FAILED(factory->CreateSwapChainForComposition(dxgiDevice.Get(), &swapDesc, nullptr, &compSwap)))
            throw std::runtime_error("Could not create DirectComposition swap chain for overlay");
        swapChain_ = compSwap;
        factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);

        if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&compDevice_))) ||
            FAILED(compDevice_->CreateTargetForHwnd(window_, TRUE, &compTarget_)) ||
            FAILED(compDevice_->CreateVisual(&compVisual_)) ||
            FAILED(compVisual_->SetContent(swapChain_.Get())) ||
            FAILED(compTarget_->SetRoot(compVisual_.Get())) ||
            FAILED(compDevice_->Commit()))
            throw std::runtime_error("Could not attach DirectComposition visual to overlay");

        IMGUI_CHECKVERSION();
        const CurrentContext current(ImGui::GetCurrentContext());
        context_ = ImGui::CreateContext();
        ImGui::SetCurrentContext(context_);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        wchar_t windows[MAX_PATH]{};
        GetWindowsDirectoryW(windows, MAX_PATH);
        const auto font = (std::filesystem::path(windows) / "Fonts/msyh.ttc").string();
        if (std::filesystem::exists(font)) io.FontDefault = io.Fonts->AddFontFromFileTTF(font.c_str(), 15);
        applyDpi();
        win32Ready_ = ImGui_ImplWin32_Init(window_);
        rendererReady_ = win32Ready_ && ImGui_ImplDX11_Init(device_.Get(), deviceContext_.Get());
        if (!rendererReady_) throw std::runtime_error("Could not initialize the ImGui overlay backends");
    } catch (...) {
        destroy();
        throw;
    }
}

void UiWindow::create(HWND owner, const wchar_t* title, SIZE size, SIZE minimum, std::optional<RECT> otherPanel)
{
    if (window_) return;
    destroy();
    WNDCLASSW klass{};
    klass.hInstance = GetModuleHandleW(nullptr);
    klass.lpszClassName = panelClass;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hIcon = LoadIconW(klass.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    klass.lpfnWndProc = procedure;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        throw std::runtime_error("Could not register the ImGui panel window");

    minimum_ = minimum;
    const auto dpi = GetDpiForWindow(owner);
    scale_ = dpi ? dpi / 96.f : 1;
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto& work = monitor.rcWork;
    size.cx = std::min(LONG(std::lround(size.cx * scale_)), work.right - work.left);
    size.cy = std::min(LONG(std::lround(size.cy * scale_)), work.bottom - work.top);
    const auto bounds = avatarBounds(owner);
    const auto position = panelPosition(bounds, work, size,
        {bounds.left - size.cx - panelGap, bounds.bottom - size.cy}, otherPanel);
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
    if (!CreateWindowExW(WS_EX_TOOLWINDOW, panelClass, title, style,
            position.x, position.y,
            size.cx, size.cy, owner, nullptr, klass.hInstance, this))
        throw std::runtime_error("Could not open the ImGui panel window");

    try {
        const BOOL systemDark = TRUE;
        const COLORREF caption = RGB(24, 30, 44);
        DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &systemDark, sizeof(systemDark));
        DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));

        DXGI_SWAP_CHAIN_DESC swap{};
        swap.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap.SampleDesc.Count = 1;
        swap.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap.BufferCount = 2;
        swap.OutputWindow = window_;
        swap.Windowed = TRUE;
        swap.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        auto createDevice = [&](D3D_DRIVER_TYPE driver) {
            return D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &swap,
                swapChain_.ReleaseAndGetAddressOf(), device_.ReleaseAndGetAddressOf(), nullptr, deviceContext_.ReleaseAndGetAddressOf());
        };
        if (FAILED(createDevice(D3D_DRIVER_TYPE_HARDWARE)) && FAILED(createDevice(D3D_DRIVER_TYPE_WARP)))
            throw std::runtime_error("Could not initialize the ImGui panel renderer");
        Microsoft::WRL::ComPtr<IDXGIFactory> factory;
        if (SUCCEEDED(swapChain_->GetParent(IID_PPV_ARGS(factory.GetAddressOf()))))
            factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);

        IMGUI_CHECKVERSION();
        const CurrentContext current(ImGui::GetCurrentContext());
        context_ = ImGui::CreateContext();
        ImGui::SetCurrentContext(context_);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        wchar_t windows[MAX_PATH]{};
        GetWindowsDirectoryW(windows, MAX_PATH);
        const auto font = (std::filesystem::path(windows) / "Fonts/msyh.ttc").string();
        if (std::filesystem::exists(font)) io.FontDefault = io.Fonts->AddFontFromFileTTF(font.c_str(), 16);
        applyDpi();
        win32Ready_ = ImGui_ImplWin32_Init(window_);
        rendererReady_ = win32Ready_ && ImGui_ImplDX11_Init(device_.Get(), deviceContext_.Get());
        if (!rendererReady_) throw std::runtime_error("Could not initialize the ImGui panel backends");
    } catch (...) {
        destroy();
        throw;
    }
}

void UiWindow::applyDpi()
{
    auto& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark();
    s.WindowPadding = overlay_ ? ImVec2{0, 0} : ImVec2{16, 14};
    s.FramePadding = overlay_ ? ImVec2{6, 5} : ImVec2{10, 6};
    s.ItemSpacing = overlay_ ? ImVec2{4, 4} : ImVec2{8, 7};
    s.ItemInnerSpacing = {7, 5};
    s.FrameRounding = 9;
    s.ChildRounding = 11;
    s.PopupRounding = 10;
    s.TabRounding = 8;
    s.GrabRounding = 7;
    s.ScrollbarRounding = 7;
    s.ScrollbarSize = 10;
    s.FrameBorderSize = 0.f;
    s.Colors[ImGuiCol_Text] = {.95f, .96f, .99f, 1};
    s.Colors[ImGuiCol_TextDisabled] = {.58f, .63f, .74f, 1};
    s.Colors[ImGuiCol_WindowBg] = ink;
    s.Colors[ImGuiCol_ChildBg] = {.078f, .094f, .137f, 1};
    s.Colors[ImGuiCol_PopupBg] = {.10f, .12f, .18f, 1};
    s.Colors[ImGuiCol_Border] = {.20f, .24f, .34f, .85f};
    s.Colors[ImGuiCol_FrameBg] = {.11f, .135f, .195f, 1};
    s.Colors[ImGuiCol_FrameBgHovered] = {.155f, .185f, .265f, 1};
    s.Colors[ImGuiCol_FrameBgActive] = {.195f, .23f, .32f, 1};
    s.Colors[ImGuiCol_Button] = {.14f, .17f, .245f, 1};
    s.Colors[ImGuiCol_ButtonHovered] = {.20f, .245f, .345f, 1};
    s.Colors[ImGuiCol_ButtonActive] = {.26f, .31f, .42f, 1};
    s.Colors[ImGuiCol_Header] = {.19f, .23f, .325f, 1};
    s.Colors[ImGuiCol_HeaderHovered] = {.25f, .30f, .41f, 1};
    s.Colors[ImGuiCol_HeaderActive] = {.31f, .36f, .48f, 1};
    s.Colors[ImGuiCol_Tab] = {.11f, .135f, .195f, 1};
    s.Colors[ImGuiCol_TabHovered] = {.88f, .27f, .44f, .72f};
    s.Colors[ImGuiCol_TabSelected] = {.88f, .27f, .44f, .92f};
    s.Colors[ImGuiCol_TabSelectedOverline] = {.99f, .52f, .65f, 1};
    s.Colors[ImGuiCol_SliderGrab] = {.91f, .33f, .49f, 1};
    s.Colors[ImGuiCol_SliderGrabActive] = {.99f, .45f, .60f, 1};
    s.Colors[ImGuiCol_CheckMark] = {.97f, .42f, .58f, 1};
    s.Colors[ImGuiCol_NavCursor] = {.97f, .42f, .58f, 1};
    s.ScaleAllSizes(scale_);
    s.FontScaleDpi = scale_;
}

void UiWindow::restoreSize(SIZE size)
{
    RECT rect{};
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetWindowRect(window_, &rect) ||
        !GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor))
        return;
    const auto& work = monitor.rcWork;
    const auto maxWidth = work.right - work.left, maxHeight = work.bottom - work.top;
    const auto minWidth = std::min(LONG(std::lround(minimum_.cx * scale_)), maxWidth);
    const auto minHeight = std::min(LONG(std::lround(minimum_.cy * scale_)), maxHeight);
    const auto width = std::clamp(size.cx, minWidth, maxWidth);
    const auto height = std::clamp(size.cy, minHeight, maxHeight);
    motion_.reset();
    const auto position = panelPosition(avatarBounds(GetWindow(window_, GW_OWNER)), work, {width, height},
        {rect.left, rect.top});
    SetWindowPos(window_, nullptr, position.x, position.y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void UiWindow::placeOverlay(POINT position, SIZE size, bool topmost)
{
    if (!window_) return;
    const RECT next{position.x, position.y, position.x + size.cx, position.y + size.cy};
    if (EqualRect(&next, &lastOverlayRect_) && topmost == lastOverlayTopmost_) return;
    lastOverlayRect_ = next;
    lastOverlayTopmost_ = topmost;
    const bool isTopmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    // Reordering an owned overlay can also raise the avatar over its native popup menu.
    const UINT flags = SWP_NOACTIVATE | (topmost == isTopmost ? SWP_NOZORDER : 0);
    SetWindowPos(window_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
        position.x, position.y, size.cx, size.cy, flags);
}

void UiWindow::placeBelowOwner(SIZE size, bool topmost, std::uint64_t layoutKey, bool freezeAnchor)
{
    const auto owner = GetWindow(window_, GW_OWNER);
    RECT ownerRect{};
    MONITORINFO monitor{sizeof(monitor)};
    if (!owner || !GetWindowRect(owner, &ownerRect) ||
        !GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor))
        return;
    if (!freezeAnchor && (!dockAnchor_ || dockAnchor_->layoutKey != layoutKey)) {
        RECT region{};
        if (GetWindowRgnBox(owner, &region) >= SIMPLEREGION) {
            dockAnchor_ = DockAnchor{(region.left + region.right) / 2, region.bottom, layoutKey};
        } else if (!dockAnchor_) {
            dockAnchor_ = DockAnchor{(ownerRect.right - ownerRect.left) / 2,
                ownerRect.bottom - ownerRect.top, layoutKey};
        }
    }
    const LONG anchorX = dockAnchor_ ? (ownerRect.left + dockAnchor_->centerX)
                                     : ((ownerRect.left + ownerRect.right) / 2);
    const LONG anchorY = dockAnchor_ ? (ownerRect.top + dockAnchor_->bottomY)
                                     : ownerRect.bottom;
    const auto& work = monitor.rcWork;
    const auto width = std::min(LONG(std::lround(size.cx * scale_)), work.right - work.left);
    const auto height = std::min(LONG(std::lround(size.cy * scale_)), work.bottom - work.top);
    const auto x = std::clamp(anchorX - width / 2, work.left, work.right - width);
    const auto y = std::clamp(anchorY + LONG(std::lround(1 * scale_)), work.top, work.bottom - height);
    placeOverlay({x, y}, {width, height}, topmost);
}

void UiWindow::showOverlay(bool activate) const
{
    if (!window_) return;
    const auto owner = GetWindow(window_, GW_OWNER);
    const bool topmost = owner && (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    SetWindowPos(window_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(window_, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (activate) SetForegroundWindow(window_);
}

void UiWindow::show() const
{
    const auto owner = GetWindow(window_, GW_OWNER);
    const bool topmost = (GetWindowLongPtrW(owner, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    SetWindowPos(window_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
}

void UiWindow::hide()
{
    if (window_) ShowWindow(window_, SW_HIDE);
    lastOwnerPosition_.reset();
    motion_.reset();
}

bool UiWindow::visible() const { return window_ && IsWindowVisible(window_) && !IsIconic(window_); }
bool UiWindow::takeCloseRequest() { return std::exchange(closeRequested_, false); }
bool UiWindow::takeUserResize() { return std::exchange(userResized_, false); }
bool UiWindow::takeDeactivated() { return std::exchange(deactivated_, false); }

std::optional<RECT> UiWindow::destination() const
{
    RECT panel{};
    if (!visible() || !GetWindowRect(window_, &panel)) return std::nullopt;
    if (motion_) OffsetRect(&panel, motion_->end.x - panel.left, motion_->end.y - panel.top);
    return panel;
}

void UiWindow::followOwner(const std::optional<RECT>& otherPanel)
{
    if (overlay_ || userMoving_) return;
    const auto owner = GetWindow(window_, GW_OWNER);
    RECT ownerRect{}, panel{};
    if (!GetWindowRect(owner, &ownerRect) || !GetWindowRect(window_, &panel)) return;
    const auto now = Clock::now();
    POINT target{panel.left, panel.top};
    if (motion_) {
        constexpr auto duration = std::chrono::milliseconds(165);
        target = motion_->end;
        const double t = std::min(1., std::chrono::duration<double>(now - motion_->started) / duration);
        // Different tangent weights bend diagonal moves. Both axes decelerate at the destination.
        const POINT step{bezierCoordinate(motion_->start.x, target.x, t, .48),
            bezierCoordinate(motion_->start.y, target.y, t, .63)};
        if (step.x != panel.left || step.y != panel.top) {
            SetWindowPos(window_, nullptr, step.x, step.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            GetWindowRect(window_, &panel);
        }
        if (t >= 1.) motion_.reset();
    }

    const POINT position{ownerRect.left, ownerRect.top};
    const auto previous = std::exchange(lastOwnerPosition_, position);
    const POINT delta = previous ? POINT{position.x - previous->x, position.y - previous->y} : POINT{};
    const SIZE size{panel.right - panel.left, panel.bottom - panel.top};
    const RECT planned{target.x, target.y, target.x + size.cx, target.y + size.cy};
    if (previous && delta.x == 0 && delta.y == 0 && (!otherPanel || !overlapArea(planned, *otherPanel)))
        return;
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto next = panelPosition(avatarBounds(owner), monitor.rcWork, size,
        {target.x + delta.x, target.y + delta.y}, otherPanel);
    if (next.x != target.x || next.y != target.y)
        motion_ = Motion{{panel.left, panel.top}, next, now};
}

void UiWindow::draw(const std::function<void()>& content, std::optional<RECT> otherPanel)
{
    if (!visible()) return;
    followOwner(otherPanel);
    RECT rect{};
    GetClientRect(window_, &rect);
    if (rect.right <= 0 || rect.bottom <= 0) return;
    if (resizePending_) {
        deviceContext_->OMSetRenderTargets(0, nullptr, nullptr);
        target_.Reset();
        Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(swapChain_->ResizeBuffers(0, rect.right, rect.bottom, DXGI_FORMAT_UNKNOWN, 0)) ||
            FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf()))) ||
            FAILED(device_->CreateRenderTargetView(backBuffer.Get(), nullptr, target_.GetAddressOf())))
            throw std::runtime_error("Could not resize the ImGui panel");
        resizePending_ = false;
    }
    const CurrentContext current(context_);
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    const ImGuiWindowFlags winFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
        (overlay_ ? ImGuiWindowFlags_NoBackground : 0);
    ImGui::Begin("##panel", nullptr, winFlags);
    content();
    ImGui::End();
    ImGui::Render();
    deviceContext_->OMSetRenderTargets(1, target_.GetAddressOf(), nullptr);
    const float clear[] = {overlay_ ? 0.f : ink.x, overlay_ ? 0.f : ink.y, overlay_ ? 0.f : ink.z, overlay_ ? 0.f : ink.w};
    deviceContext_->ClearRenderTargetView(target_.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    if (FAILED(swapChain_->Present(0, 0))) throw std::runtime_error("Could not present the ImGui panel");
    if (compDevice_) compDevice_->Commit();
}

LRESULT CALLBACK UiWindow::procedure(HWND window, UINT message, WPARAM value, LPARAM data)
{
    if (message == WM_NCCREATE) {
        const auto create = reinterpret_cast<CREATESTRUCTW*>(data);
        auto* panel = static_cast<UiWindow*>(create->lpCreateParams);
        panel->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(panel));
    }
    auto* panel = reinterpret_cast<UiWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!panel) return DefWindowProcW(window, message, value, data);
    const CurrentContext current(panel->context_);
    if (panel->win32Ready_ && ImGui_ImplWin32_WndProcHandler(window, message, value, data)) return 1;
    switch (message) {
    case WM_ACTIVATE:
        if (panel->overlay_ && LOWORD(value) == WA_INACTIVE) panel->deactivated_ = true;
        break;
    case WM_CLOSE:
        panel->closeRequested_ = true;
        panel->hide();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        panel->resizePending_ = true;
        break;
    case WM_ENTERSIZEMOVE:
        panel->userMoving_ = true;
        panel->motion_.reset();
        break;
    case WM_EXITSIZEMOVE:
        panel->userMoving_ = false;
        panel->lastOwnerPosition_.reset();
        panel->userResized_ = true;
        break;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(data)->ptMinTrackSize = {
            LONG(std::lround(panel->minimum_.cx * panel->scale_)), LONG(std::lround(panel->minimum_.cy * panel->scale_))};
        return 0;
    case WM_DPICHANGED: {
        panel->scale_ = LOWORD(value) / 96.f;
        panel->lastOwnerPosition_.reset();
        if (panel->context_) panel->applyDpi();
        const auto& rect = *reinterpret_cast<RECT*>(data);
        SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_NCDESTROY:
        panel->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, value, data);
}
}
